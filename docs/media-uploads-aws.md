# Media uploads: AWS EC2 deployment checklist

This guide covers the production checks for Chat Room attachments and CryptoSquare
images/videos. The permanent media objects are stored in Cloudflare R2; the EC2
container uses local temporary storage while receiving chunks and transcoding.

## Required application configuration

Keep these variables in the server's root `.env` file (not in Git):

```dotenv
CLOUD_ACCOUNT_ID=your_cloudflare_account_id
BUCKET_NAME=your_r2_bucket_name
CLOUD_PUBLIC_URI=https://your-public-r2-domain
ACCESS_KEY_ID=your_r2_access_key_id
SECRET_ACCESS_KEY=your_r2_secret_access_key
```

The R2 API token should be scoped to the media bucket and permit object writes,
object listing, and object deletion. The code uses PutObject for uploads and
ListObjectsV2/DeleteObjects for room/account media cleanup. The public URL must
resolve over HTTPS and serve the uploaded objects with their stored Content-Type.
Do not paste the secret values into GitHub, browser JavaScript, or logs.

## Build and deploy the backend container

Run these commands from the repository directory on the EC2 instance:

```bash
docker compose config -q
docker compose build --no-cache node-backend
docker compose up -d --force-recreate node-backend
docker compose ps
docker compose exec node-backend sh -lc 'command -v ffmpeg && ffmpeg -version && command -v ffprobe && ffprobe -version'
curl -fsS http://127.0.0.1:7070/health
```

The Node container now installs native FFmpeg and FFprobe. The npm package
`fluent-ffmpeg` is a wrapper and does not supply those executables.

The Compose file binds Node port 7070 to `127.0.0.1` on the EC2 host. This is
appropriate when Nginx runs directly on the same EC2 instance and proxies to
`http://127.0.0.1:7070`. If your proxy is in another container, on another
instance, or an ALB targets port 7070 directly, review that network path before
deploying this binding change.

## Host Nginx checks

The repository does not contain the active host Nginx configuration. Inspect it
before editing:

```bash
sudo nginx -T
```

Ensure the active application proxy location has a request limit that allows
the existing single-file image/document uploads (the browser sends those one at
a time, with a 50 MiB maximum), and a sufficiently long timeout for the R2
upload. A practical starting point is:

```nginx
client_max_body_size 55m;
proxy_read_timeout 300s;
proxy_send_timeout 300s;
```

Apply these in the location/server actually handling the application requests.
Chat Room videos and CryptoSquare media are now sent in 512 KiB chunks, so they
do not need a 200 MiB Nginx body limit. Keep the existing WebSocket upgrade
headers for `/ws/chat`; the chat room needs the WebSocket connection as well
as the HTTP upload routes.

After a change, validate before reloading:

```bash
sudo nginx -t
sudo systemctl reload nginx
```

## EC2 storage and memory checks

CryptoSquare writes the source video and two FFmpeg renditions to temporary
disk before uploading them to R2. Chat Room chunk uploads also use temporary
disk. Docker's writable layers and container temporary directories ultimately
consume EC2 storage, so check the filesystem that contains Docker's data root:

```bash
df -hT /
df -ih /
free -h
docker system df -v
docker inspect --format 'OOMKilled={{.State.OOMKilled}} ExitCode={{.State.ExitCode}}' cordex-node
docker compose logs --since=30m node-backend
```

Keep several GiB free while testing media uploads. Do not use
`docker system prune --volumes` or `docker compose down -v` as routine cleanup;
those commands can remove persistent database volumes. If the container has
been OOM-killed, reduce concurrent video activity or move transcoding to a
larger worker rather than simply increasing the upload limit.

## Security-group and network checks

- Public inbound web traffic should reach 80/443 only (or the ports used by
  your configured load balancer).
- Do not expose Node 7070, MongoDB 27017, or MySQL 3306 to the public Internet.
  With the current Compose binding, Node 7070 should be reachable locally on
  the EC2 host only.
- Restrict SSH (22) to the administrator's known source IP where possible.
- Confirm Nginx can still reach `127.0.0.1:7070` after the container is recreated.

## End-to-end smoke test

1. In a Chat Room, upload a short MP4. In the browser Network tab, check the
   `/api/chat/upload/init`, chunk PUTs, and `/api/chat/upload/:id/complete`
   requests. The final attachment response should contain an R2 URL and
   `kind: "video"`.
2. In CryptoSquare, upload a short MP4 or MOV. The status endpoint should move
   through `uploading`, `processing`, and `ready`. The returned media should
   include the original URL and both `video480p` and `video720p`.
3. Open the resulting URLs directly and confirm that the browser can play the
   videos. Confirm the public object endpoint responds with the correct video
   Content-Type and supports byte-range requests for seeking.
4. If processing fails, inspect the `error` field from
   `GET /api/upload/status/:id` and the Node logs. Check FFmpeg/FFprobe, free
   disk, container OOM status, and R2 permissions before changing limits.

## Deployment architecture note

CryptoSquare upload sessions and processing status are held in the Node process
memory. Run one backend instance for this implementation. Restarting or
recreating the container invalidates in-progress sessions (completed media
already stored in R2 remains there). If you later add multiple backend replicas
or an ALB, move upload-session state to shared storage such as Redis and use a
shared job/worker design before scaling horizontally.
