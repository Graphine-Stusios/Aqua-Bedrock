# Shared IPC protocol

The launcher/native boundary will use versioned JSON messages over a local,
user-scoped Windows named pipe. Phase 1 defines the boundary only; do not accept
arbitrary paths or commands from the UI.

Initial envelope:

```json
{
  "protocol": 1,
  "request_id": "uuid",
  "type": "status.get",
  "payload": {}
}
```

Every request must be validated, bounded in size, and restricted to an allowlist.
The pipe must use a per-user ACL and reject unexpected clients.
