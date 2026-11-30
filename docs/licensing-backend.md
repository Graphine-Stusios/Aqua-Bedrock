# Licensing backend requirements

License activation is not implemented in the launcher. No service URL or trusted
signing public key is configured, so the client must not claim an activation or
unlock state. This document describes the backend contract needed before a
client can be implemented and verified. It does not include payment processing.

## API

- `POST /v1/activations` accepts a license key, product identifier, client
  version, device public key, and a one-time request nonce. Over HTTPS, the
  service validates the key, binds the device subject to the license, and
  returns a signed entitlement. Repeated activation by the same device should
  be idempotent.
- `POST /v1/entitlements/refresh` accepts the device identity and a
  nonce-bound signature made by its private key. The service rechecks license,
  device, and revocation state, then returns a fresh signed entitlement.
- `DELETE /v1/devices/{device_id}` revokes that device binding after an
  authenticated, nonce-bound device proof. License administrators need a
  separate authenticated server-side operation to revoke a license or binding.

Activation and refresh responses should describe product, device-key
thumbprint, entitled feature identifiers, issue/not-before/expiry times,
offline-grace expiry, unique token ID, and signing-key ID. Use a standard
signed format such as compact JWS with EdDSA (Ed25519); reject unknown
algorithms, keys, products, features, and malformed or expired claims. Error
responses should distinguish invalid/revoked licenses, device-limit conflicts,
and temporary service failures without exposing whether a guessed key is
nearly valid.

## Server storage and controls

Use a relational database with at least:

- `licenses`: random internal ID, keyed-HMAC lookup digest (not a plaintext
  license key), product, status, device limit, and entitlement policy.
- `devices`: license ID, device ID, public-key thumbprint, status, and
  activation/revocation timestamps.
- `audit_events`: activation, refresh, device removal, and license revocation
  events with actor, time, and request correlation ID.

Apply rate limits to activation and refresh by network source, license digest,
and device; use generic invalid-key responses and log abuse signals without
logging submitted keys or bearer tokens. Require authenticated administrative
controls for license creation, policy changes, and revocation.

Keep the Ed25519 signing private key in a managed KMS/HSM with restricted
signing permissions, rotation, audit logs, and tested backup/recovery. The
launcher receives only the corresponding public verification key(s), pinned
in a signed release. Support key IDs and an overlap period for safe public-key
rotation. The service also needs HTTPS hosting, a database, secret management,
rate limiting, monitoring, and an operator-authenticated revocation workflow.

## Offline verification

The client may cache only a signed entitlement and a device key protected by
Windows CNG/DPAPI. It verifies the signature, product, device-key thumbprint,
claim times, and configured offline-grace deadline locally. The grace duration
is a server policy; a client-side clock rollback check can improve diagnostics
but cannot make a compromised local machine trustworthy. Revocations cannot
take effect on a fully offline client until its cached grace period ends.

The launcher must derive locked features from verified entitlement claims,
never from a locally editable boolean or license string. Without the service
URL and pinned public key, activation stays explicitly unavailable. No payment
provider is required by this contract.
