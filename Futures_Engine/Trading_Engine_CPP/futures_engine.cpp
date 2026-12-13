#define ASIO_STANDALONE

#include <asio.hpp>
#include <iostream>
#include <sstream>
#include <iomanip>
#include <string>
#include <optional>
#include <cmath>
#include <vector>
#include <map>
#include <set>
#include <deque>
#include <unordered_map>
#include <algorithm>
#include <chrono>
#include <atomic>

using asio::ip::tcp;


// Ordered implementation modules. These are included into one translation unit
// deliberately, preserving the original symbol visibility and runtime semantics.
#include "futures_core.inc"
#include "account_manager.inc"
#include "symbol_book.inc"
#include "protocol.inc"
#include "engine_runtime.inc"
