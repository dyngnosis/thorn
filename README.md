# Thorn

Thorn is a lightweight pub/sub event broker written in C99. Clients publish events to named topics; subscribers receive them in real time. Retained messages are stored in a per-topic ring buffer and delivered to new subscribers on connection. An HTTP management API on a separate port exposes broker statistics, topic details, and connected client information.

## Features

- Text-line protocol over TCP (port 4006 by default)
- Topic wildcard subscriptions (`*` single-level, `#` multi-level)
- Retained message ring buffer per topic with configurable TTL
- HTTP management API (port 4007)
- Snapshot persistence to JSON-lines on disk; restored on startup
- Token-based authentication with optional auth file
- Single-threaded epoll event loop — no locking overhead on the hot path
- Slow-consumer handling: messages are dropped rather than blocking publishers

## Building

```
make
```

Requires: gcc, make, POSIX.1-2008 (Linux with epoll).

## Running

```
./thorn [options]

  -p <port>     Broker protocol port (default: 4006)
  -m <port>     HTTP management port (default: 4007)
  -r <count>    Retained message ring size per topic (default: 100)
  -s <dir>      Snapshot directory for retained message persistence
  -a <file>     Auth file (format: client_id:password, one per line)
  -d            Enable debug logging
  -h            Show help
```

### Docker

```
docker compose up
```

Retained messages are persisted to the `thorn_data` Docker volume.

## Protocol

Connections are plain TCP on port 4006. Commands and responses are CRLF-terminated text lines. Payload data follows a length-prefix line.

### Commands

#### CONNECT

```
CONNECT <client_id> [password]\r\n
```

Authenticate and register the connection. If no auth file is configured, `password` is ignored.

Response: `+OK connected as <client_id>` or `-ERR authentication failed`

#### PUB

```
PUB <topic> [retain] [<ttl_seconds>]\r\n
<length>\r\n
<payload>\r\n
```

Publish a message to `topic`. If `retain` is specified the message is stored in the topic ring buffer and delivered to future subscribers. `ttl_seconds` sets a per-message TTL after which it is evicted from the ring buffer.

Response: `+OK` or `-ERR <reason>`

Example:
```
PUB sensors/temperature retain 300\r\n
12\r\n
{"v": 23.4}\r\n
```

#### SUB

```
SUB <topic_pattern> [qos]\r\n
```

Subscribe to a topic or topic pattern. `*` matches one path segment; `#` matches any remaining segments. On subscription, retained messages are immediately delivered.

Response: `+OK subscribed <pattern>`

Examples:
```
SUB sensors/#\r\n
SUB sport/football/*\r\n
SUB alerts/critical\r\n
```

#### UNSUB

```
UNSUB <topic_pattern>\r\n
```

Remove a subscription.

Response: `+OK unsubscribed <pattern>`

#### PING

```
PING\r\n
```

Response: `PONG`

#### LIST

```
LIST\r\n
```

Response: `+LIST <count>` followed by one pattern per line.

#### DISCONNECT

```
DISCONNECT\r\n
```

Response: `+OK goodbye`, then server closes the connection.

### Delivered messages

When a published message matches a subscription, the broker pushes:

```
MSG <topic>\r\n
<length>\r\n
<payload>\r\n
```

### Example session

```
$ telnet localhost 4006
CONNECT myapp secret123
+OK connected as myapp
SUB sensors/#
+OK subscribed sensors/#
MSG sensors/temperature
12
{"v": 23.4}
PING
PONG
DISCONNECT
+OK goodbye
```

## HTTP Management API

All endpoints return JSON. The management API is intended for internal tooling and monitoring dashboards.

### GET /health

Returns broker liveness status.

```json
{"status": "ok"}
```

### GET /stats

Returns aggregate broker statistics.

```json
{
  "uptime_ms": 3600000,
  "active_connections": 12,
  "total_published": 840231,
  "total_delivered": 2104892,
  "total_dropped": 14,
  "topic_count": 38
}
```

### GET /topics

Returns a summary list of all active topics.

```json
[
  {
    "name": "sensors/temperature",
    "subscriber_count": 4,
    "retained_count": 1,
    "total_published": 12034
  }
]
```

### GET /topics/{topic}

Returns detailed information for a specific topic, including subscriber client IDs and retained message metadata.

### DELETE /topics/{topic}

Clears the retained message ring buffer for the topic. Active subscribers are unaffected.

```json
{"cleared": true}
```

### GET /clients

Returns a list of connected broker clients.

```json
[
  {
    "client_id": "myapp",
    "fd": 7,
    "authed": true,
    "subscription_count": 3,
    "msgs_received": 1024,
    "msgs_sent": 49002,
    "msgs_dropped": 0,
    "connected_ms": 18400
  }
]
```

### DELETE /clients/{id}

Forcibly disconnects a client by client ID.

```json
{"disconnected": true}
```

## Auth file format

One entry per line, `#` lines are comments:

```
# client_id:password
publisher1:s3cr3tpass
subscriber1:r0only
```

The server reloads the auth file on `SIGHUP`.

## Topic patterns

| Pattern | Matches |
|---|---|
| `sensors/temperature` | Exact topic |
| `sensors/*` | `sensors/temperature`, `sensors/humidity` — one level only |
| `sensors/#` | `sensors/temperature`, `sensors/room1/humidity` — any depth |
| `sport/football/#` | `sport/football/scores`, `sport/football/scores/live` |

## Persistence

If `-s <dir>` is specified, Thorn writes a snapshot of all retained messages to `<dir>/thorn_snapshot.jsonl` on shutdown (SIGTERM) and restores it on startup. Each line is a JSON object:

```json
{"topic":"sensors/temperature","payload_b64":"eyJ2IjogMjMuNH0=","ttl":300,"ts":1700000000}
```

## Signals

| Signal | Action |
|---|---|
| `SIGTERM` | Graceful shutdown; flush retained messages to disk |
| `SIGINT` | Same as SIGTERM |
| `SIGHUP` | Reload auth file |
