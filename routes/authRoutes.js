/*
 * ─── RUN THIS SQL ONCE before starting the server ───
 * ALTER TABLE pending_users
 *   ADD COLUMN attempts      INT      NOT NULL DEFAULT 0,
 *   ADD COLUMN locked_until  DATETIME NULL,
 *   ADD COLUMN last_sent_at  DATETIME NULL,
 *   ADD COLUMN resend_count  INT      NOT NULL DEFAULT 0;
 */
const express = require('express');
const router = express.Router();
const path = require('path');
const bcrypt = require('bcryptjs');
const jwt = require('jsonwebtoken');
const crypto = require('crypto');

const { conn, jwtSecret, getConnection } = require('../Databases/MySQL/db_connection');
const { createUserWallets } = require('../Wallets_Config/walletServices');
const sendVerificationEmail = require('../mailer');
const verifyToken = require('../middle/middleware');
const { generateUniqueWalletId } = require('../Wallets_Config/walletIdGenerator');
const { SocialProfile } = require('../Databases/MongoDB/social_models');

function isValidEmail(email) {
    const regex = /^[a-zA-Z0-9._%+-]+@[a-zA-Z0-9.-]+\.com$/;
    return regex.test(email);
}

function sendResponse(res, statusCode, success, message, data = null) {
    return res.status(statusCode).json({ success, message, data });
}

// crypto.randomInt instead of Math.random: codes are no longer guessable from earlier ones
function generateCode() {
    return String(crypto.randomInt(100000, 1000000));
}

function setAuthCookie(res, token) {
    res.cookie('token', token, {
        httpOnly: true,
        secure: false,
        sameSite: 'Lax',
        maxAge: 24 * 60 * 60 * 1000
    });
}

function query(connection, sql, params) {
    return new Promise((resolve, reject) => {
        connection.query(sql, params, (err, result) => (err ? reject(err) : resolve(result)));
    });
}
function beginTransaction(connection) {
    return new Promise((resolve, reject) => connection.beginTransaction((err) => (err ? reject(err) : resolve())));
}
function commit(connection) {
    return new Promise((resolve, reject) => connection.commit((err) => (err ? reject(err) : resolve())));
}
function rollback(connection) {
    return new Promise((resolve) => connection.rollback(() => resolve()));
}
function createUserWalletsAsync(connection, userId) {
    return new Promise((resolve, reject) => {
        createUserWallets(connection, userId, (err, wallets) => (err ? reject(err) : resolve(wallets)));
    });
}

// ================= SOCIAL PROFILE HELPER =================
async function ensureSocialProfile(userId, username, email) {
    return SocialProfile.findOneAndUpdate(
        { userId },
        {
            $setOnInsert: {
                userId, username, email, displayName: username, bio: '', avatarUrl: '', coverUrl: '',
                isVerified: false, followersCount: 0, followingCount: 0, postsCount: 0,
            },
        },
        { upsert: true, returnDocument: 'after', setDefaultsOnInsert: true }
    );
}

// ================= LIMITS =================
const CODE_EXPIRY_MS   = 10 * 60 * 1000;
const RESEND_COOLDOWN  = 60 * 1000;        // wait between emails
const MAX_RESENDS      = 3;                // per pending signup
const MAX_TRIES        = 5;                // wrong codes before lockout
const LOCK_MS          = 5 * 60 * 1000;    // lockout length
const DEMO_AMOUNT = 50000.00;
const DEMO_THRESHOLD = 1000;   // demo funds can be claimed whenever the TOTAL valuation is below this
// Wallet APIs are called on the server itself (loopback), with the user's own cookie, so the
// number used to award demo funds is exactly the number the dashboard shows. Never build this
// from the Host header (that would be an SSRF hole).
const INTERNAL_BASE = process.env.INTERNAL_BASE_URL || ('http://127.0.0.1:' + (process.env.PORT || 3000));

// Tiny in-memory IP limiter (no extra package). Resets on server restart.
const hits = new Map();
function allow(key, max, windowMs) {
    const now = Date.now();
    const arr = (hits.get(key) || []).filter(t => now - t < windowMs);
    if (arr.length >= max) { hits.set(key, arr); return false; }
    arr.push(now); hits.set(key, arr); return true;
}
setInterval(() => { const now = Date.now(); for (const [k, v] of hits) if (!v.some(t => now - t < 3600000)) hits.delete(k); }, 600000).unref();
const tooMany = (res, seconds, msg) =>
    sendResponse(res, 429, false, msg || 'Too many requests. Please wait a moment.', { retryAfter: Math.ceil(seconds) });

// ================= REGISTER PAGE =================
router.get('/register', (req, res) => {
    res.sendFile(path.join(__dirname, '../Frontend/Auth_UI/register.html'));
});

// ================= REGISTER USER =================
// The email is sent in the BACKGROUND. The response goes out as soon as the
// pending row is saved, so the browser reaches /verify-email immediately.
router.post('/register', (req, res) => {

    if (!allow('reg:' + req.ip, 10, 15 * 60 * 1000)) return tooMany(res, 900);

    const username = req.body.name?.trim();
    const email = req.body.email?.trim();
    const password = req.body.password?.trim();
    const confirmPassword = req.body.confirmPassword?.trim();

    if (!username || !email || !password || !confirmPassword)
        return sendResponse(res, 400, false, 'All fields are required');
    if (!isValidEmail(email))
        return sendResponse(res, 400, false, 'Invalid email format');
    if (password.length < 8)
        return sendResponse(res, 400, false, 'Password must be at least 8 characters');
    if (password !== confirmPassword)
        return sendResponse(res, 400, false, 'Passwords do not match');

    conn.query('SELECT id FROM users WHERE email = ?', [email], (err, result) => {

        if (err) return sendResponse(res, 500, false, 'Database error');
        if (result.length > 0) return sendResponse(res, 409, false, 'Email already exists');

        // Re-registering the same email must not be a way around the resend cooldown
        conn.query('SELECT last_sent_at FROM pending_users WHERE email = ?', [email], (err, rows) => {

            if (err) return sendResponse(res, 500, false, 'Database error');

            if (rows.length) {
                const wait = RESEND_COOLDOWN - (Date.now() - new Date(rows[0].last_sent_at || 0).getTime());
                if (wait > 0)
                    return tooMany(res, wait / 1000, 'A code was just sent. Check your inbox.');
            }

            bcrypt.hash(password, 10, (err, hashedPassword) => {

                if (err) return sendResponse(res, 500, false, 'Password hashing failed');

                const code = generateCode();
                const now = new Date();
                const expiresAt = new Date(now.getTime() + CODE_EXPIRY_MS);

                conn.query('DELETE FROM pending_users WHERE email = ?', [email], async () => {

                    let pendingId;
                    try {
                        pendingId = await generateUniqueWalletId(conn, 'pending_users', 'id', 'UID');
                    } catch (idErr) {
                        return sendResponse(res, 500, false, 'Could not generate a pending user id');
                    }

                    const insertPendingSql =
                        `INSERT INTO pending_users
                            (id, username, email, password, verification_code, expires_at, attempts, locked_until, last_sent_at, resend_count)
                         VALUES (?, ?, ?, ?, ?, ?, 0, NULL, ?, 0)`;

                    conn.query(insertPendingSql, [pendingId, username, email, hashedPassword, code, expiresAt, now], (err) => {

                        if (err) return sendResponse(res, 500, false, 'Insert failed');

                        // Answer first, send after. The user is already on the verify page.
                        sendResponse(res, 201, true, 'Account created. Check your email for the code.', { email });

                        sendVerificationEmail(email, code)
                            .catch((mailErr) => console.error('⚠️ Verification email failed for', email, mailErr));
                    });
                });
            });
        });
    });
});

// ================= RESEND CODE =================
router.post('/resend-code', (req, res) => {

    if (!allow('resend:' + req.ip, 10, 15 * 60 * 1000)) return tooMany(res, 900);

    const email = req.body.email?.trim();
    if (!email) return sendResponse(res, 400, false, 'Email required');

    conn.query('SELECT * FROM pending_users WHERE email = ?', [email], (err, rows) => {

        if (err) return sendResponse(res, 500, false, 'Database error');
        if (!rows.length) return sendResponse(res, 404, false, 'No pending signup found. Please register again.');

        const p = rows[0];

        if (p.locked_until && new Date(p.locked_until).getTime() > Date.now())
            return tooMany(res, (new Date(p.locked_until).getTime() - Date.now()) / 1000, 'Too many wrong codes. Try again later.');

        const wait = RESEND_COOLDOWN - (Date.now() - new Date(p.last_sent_at || 0).getTime());
        if (wait > 0) return tooMany(res, wait / 1000, 'Please wait before requesting another code.');

        if (p.resend_count >= MAX_RESENDS)
            return sendResponse(res, 429, false, 'Resend limit reached. Contact support or register again later.');

        const code = generateCode();
        const now = new Date();

        // New code replaces the old one, and the wrong-attempt counter starts fresh
        conn.query(
            `UPDATE pending_users
                SET verification_code = ?, expires_at = ?, attempts = 0, locked_until = NULL,
                    last_sent_at = ?, resend_count = resend_count + 1
              WHERE email = ?`,
            [code, new Date(now.getTime() + CODE_EXPIRY_MS), now, email],
            (err) => {
                if (err) return sendResponse(res, 500, false, 'Could not resend the code');

                sendResponse(res, 200, true, 'New code sent.');

                sendVerificationEmail(email, code)
                    .catch((mailErr) => console.error('⚠️ Resend email failed for', email, mailErr));
            }
        );
    });
});

// ================= VERIFY EMAIL PAGE =================
router.get('/verify-email', (req, res) => {
    res.sendFile(path.join(__dirname, '../Frontend/Auth_UI/verify-email.html'));
});

// ================= VERIFY EMAIL =================
router.post('/verify-email', async (req, res) => {

    if (!allow('verify:' + req.ip, 30, 15 * 60 * 1000)) return tooMany(res, 900);

    const email = req.body.email?.trim();
    const code = req.body.code?.trim();

    if (!email || !code)
        return sendResponse(res, 400, false, 'Email and code required');

    let pending;
    try {
        const result = await new Promise((resolve, reject) => {
            conn.query('SELECT * FROM pending_users WHERE email = ?', [email], (err, result) => (err ? reject(err) : resolve(result)));
        });
        if (!result.length)
            return sendResponse(res, 404, false, 'No pending user found');
        pending = result[0];
    } catch (err) {
        return sendResponse(res, 500, false, 'Database error');
    }

    // Locked out after too many wrong codes
    if (pending.locked_until && new Date(pending.locked_until).getTime() > Date.now())
        return tooMany(res, (new Date(pending.locked_until).getTime() - Date.now()) / 1000, 'Too many wrong codes. Try again later.');

    if (new Date(pending.expires_at).getTime() < Date.now())
        return sendResponse(res, 400, false, 'Code expired. Request a new one.');

    // Constant-time comparison
    const a = Buffer.from(String(pending.verification_code));
    const b = Buffer.from(code);
    const match = a.length === b.length && crypto.timingSafeEqual(a, b);

    if (!match) {
        const attempts = (pending.attempts || 0) + 1;

        if (attempts >= MAX_TRIES) {
            const lockedUntil = new Date(Date.now() + LOCK_MS);
            conn.query('UPDATE pending_users SET attempts = 0, locked_until = ? WHERE email = ?', [lockedUntil, email]);
            return tooMany(res, LOCK_MS / 1000, 'Too many wrong codes. Try again in 5 minutes.');
        }

        conn.query('UPDATE pending_users SET attempts = ? WHERE email = ?', [attempts, email]);
        return sendResponse(res, 400, false, 'That code is wrong.', { attemptsLeft: MAX_TRIES - attempts });
    }

    // ---- Code is correct: one real transaction on one dedicated connection ----
    let connection;
    try {
        connection = await getConnection();
    } catch (e) {
        return sendResponse(res, 500, false, 'Could not acquire a database connection.');
    }

    try {
        await beginTransaction(connection);

        const userId = await generateUniqueWalletId(connection, 'users', 'id', 'UID');

        await query(connection,
            'INSERT INTO users (id, username, email, password) VALUES (?, ?, ?, ?)',
            [userId, pending.username, pending.email, pending.password]);

        const accountNumber = await generateUniqueWalletId(connection, 'accounts', 'account_number', 'ACC');

        await query(connection,
            'INSERT INTO accounts (user_id, account_number, balance, status) VALUES (?, ?, ?, ?)',
            [userId, accountNumber, 0, 'ACTIVE']);

        const wallets = await createUserWalletsAsync(connection, userId);

        const holdingId = await generateUniqueWalletId(connection, 'spot_holdings', 'holding_id', 'HLD');

        await query(connection,
            `INSERT INTO spot_holdings
                (holding_id, wallet_id, symbol, available_quantity, locked_quantity, average_buy_price, total_cost)
             VALUES (?, ?, 'USDT', 0.00, 0.00, 1.00, 0.00)`,
            [holdingId, wallets.spotWalletId]);

        await query(connection, 'DELETE FROM pending_users WHERE email = ?', [email]);

        await commit(connection);

        try {
            await ensureSocialProfile(userId, pending.username, pending.email);
        } catch (profileErr) {
            console.error('⚠️ Social profile creation failed:', profileErr);
        }

        const token = jwt.sign(
            { id: userId, email: pending.email, username: pending.username },
            jwtSecret,
            { expiresIn: '3d' }
        );
        setAuthCookie(res, token);

        return sendResponse(res, 200, true, 'Email verified and account created successfully!',
            { userId, accountNumber, wallets, redirectTo: '/dashboard' });
    } catch (err) {
        console.error('⚠️ verify-email transaction failed:', err);
        await rollback(connection);
        return sendResponse(res, 500, false, 'Account creation failed: ' + err.message);
    } finally {
        connection.release();
    }
});

// ================= LOGIN PAGE =================
router.get('/login', (req, res) => {
    res.sendFile(path.join(__dirname, '../Frontend/Auth_UI/login.html'));
});

// ================= LOGIN USER =================
router.post('/login', (req, res) => {

    // Slows down password guessing from one IP
    if (!allow('login:' + req.ip, 20, 15 * 60 * 1000)) return tooMany(res, 900, 'Too many login attempts. Try again later.');

    const email    = req.body.email?.trim();
    const password = req.body.password?.trim();

    if (!email || !password)
        return sendResponse(res, 400, false, 'Email and password required');

    conn.query('SELECT * FROM users WHERE email = ?', [email], (err, result) => {

        if (err)              return sendResponse(res, 500, false, 'Database error');
        if (!result.length)   return sendResponse(res, 401, false, 'Invalid credentials');

        const user = result[0];

        bcrypt.compare(password, user.password, (err, isMatch) => {

            if (err || !isMatch)
                return sendResponse(res, 401, false, 'Invalid credentials');

            const token = jwt.sign(
                { id: user.id, email: user.email, username: user.username },
                jwtSecret,
                { expiresIn: '1d' }
            );

            setAuthCookie(res, token);
            return sendResponse(res, 200, true, 'Login successful', { redirectTo: '/dashboard' });
        });
    });
});

// ================= DASHBOARD PAGE =================
router.get('/dashboard', verifyToken, (req, res) => {
    res.sendFile(path.join(__dirname, '../Frontend/dashboard.html'));
});

// ================= DASHBOARD API =================
router.get('/api/dashboard', verifyToken, (req, res) => {

    const userId = req.user.id;

    conn.query(
        `SELECT u.id, u.username, u.email, u.created_at,
                a.user_id, a.account_number, a.balance, a.status
         FROM users u
         LEFT JOIN accounts a ON a.user_id = u.id
         WHERE u.id = ?`,
        [userId],
        async (err, result) => {

            if (err)            return sendResponse(res, 500, false, 'Database error');
            if (!result.length) return sendResponse(res, 404, false, 'User not found');

            const row = result[0];

            let socialProfile = null;
            try {
                socialProfile = await ensureSocialProfile(row.id, row.username, row.email);
            } catch (profileErr) {
                console.error('⚠️ Social profile fetch/create failed for', row.username, profileErr);
            }

            return sendResponse(res, 200, true, 'Welcome', {
                user: { id: row.id, username: row.username, email: row.email, created_at: row.created_at },
                account: {
                    user_id:        row.user_id,
                    account_number: row.account_number,
                    balance:        parseFloat(row.balance || 0),
                    status:         row.status
                },
                socialProfile
            });
        }
    );
});

// ================= TOTAL VALUATION (Funding + Spot + Futures) =================
// Same three APIs, and the same field for each, that the Profile page uses for "Portfolio division".
const WALLET_SOURCES = [
    { key: 'funding', path: '/api/wallets/funding', pick: d => d.totalValue },
    { key: 'spot',    path: '/api/wallets/spot',    pick: d => d.totalValue },
    { key: 'futures', path: '/api/wallets/futures', pick: d => d.walletBalance },
];
const round2 = n => Math.round(n * 100) / 100;
const money = n => '$' + Number(n).toLocaleString('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 });

function poolQuery(sql, params = []) {
    return new Promise((resolve, reject) => {
        conn.query(sql, params, (err, result) => (err ? reject(err) : resolve(result)));
    });
}

async function fetchWalletValue(src, cookie) {
    const r = await fetch(INTERNAL_BASE + src.path, { headers: { cookie }, signal: AbortSignal.timeout(5000) });
    if (r.status === 404) return 0;                       // no wallet yet = 0, same as the Profile page
    const body = await r.json();
    if (!r.ok || !body.success) throw new Error(src.key + ' wallet lookup failed (' + r.status + ')');
    return Math.max(0, Number(src.pick(body.data)) || 0);
}

// Throws if ANY wallet cannot be read. Callers must fail closed: a missing wallet must never
// be treated as "balance is low".
async function getTotalValuation(cookie) {
    const [funding, spot, futures] = await Promise.all(WALLET_SOURCES.map(s => fetchWalletValue(s, cookie)));
    return { funding: round2(funding), spot: round2(spot), futures: round2(futures), total: round2(funding + spot + futures) };
}

// ================= VALUATION API =================
router.get('/api/valuation', verifyToken, async (req, res) => {

    if (!allow('val:' + req.ip, 90, 60 * 1000)) return tooMany(res, 60);

    try {
        const v = await getTotalValuation(req.headers.cookie || '');
        return sendResponse(res, 200, true, 'Valuation', {
            ...v,
            demoThreshold: DEMO_THRESHOLD,
            demoEligible: v.total < DEMO_THRESHOLD,
        });
    } catch (err) {
        console.error('valuation error:', err.message);
        return sendResponse(res, 503, false, 'Could not calculate your total valuation right now.');
    }
});

// ================= DEMO FUNDS =================
// POST /api/demo-funds
// Granted whenever the user's TOTAL valuation (Funding + Spot + Futures) is below DEMO_THRESHOLD.
// The amount is credited to the funding account (accounts.balance).
const demoInFlight = new Set();   // blocks double-clicks / parallel requests from the same user

router.post('/api/demo-funds', verifyToken, async (req, res) => {

    const userId = req.user.id;

    if (!allow('demo:' + req.ip, 20, 15 * 60 * 1000)) return tooMany(res, 900);
    if (demoInFlight.has(userId)) return sendResponse(res, 429, false, 'Your request is already being processed.');
    demoInFlight.add(userId);

    try {
        let v;
        try {
            v = await getTotalValuation(req.headers.cookie || '');
        } catch (err) {
            console.error('demo-funds valuation error:', err.message);
            return sendResponse(res, 503, false, 'Could not verify your total balance. Please try again.');
        }

        if (v.total >= DEMO_THRESHOLD) {
            return sendResponse(res, 400, false,
                `Demo funds are available when your total balance is below ${money(DEMO_THRESHOLD)}. Your total is ${money(v.total)}.`,
                { total: v.total, threshold: DEMO_THRESHOLD });
        }

        const result = await poolQuery('UPDATE accounts SET balance = balance + ? WHERE user_id = ?', [DEMO_AMOUNT, userId]);
        if (!result.affectedRows) return sendResponse(res, 404, false, 'Account not found');

        const rows = await poolQuery('SELECT balance FROM accounts WHERE user_id = ?', [userId]);

        return sendResponse(res, 200, true, 'Demo funds credited successfully!', {
            credited:   DEMO_AMOUNT,
            newBalance: parseFloat(rows[0]?.balance || 0),
            totalBefore: v.total,
            newTotal:    round2(v.total + DEMO_AMOUNT),
        });
    } catch (err) {
        console.error('demo-funds error:', err);
        return sendResponse(res, 500, false, 'Failed to credit demo funds');
    } finally {
        demoInFlight.delete(userId);
    }
});

// ================= LOGOUT =================
router.get('/logout', (req, res) => {
    res.clearCookie('token');
    res.redirect('/login');
});

module.exports = router;