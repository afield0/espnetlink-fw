# Tracker beta 3 remote settings

Enable Vehicle Tracking and configure the HTTPS Home Assistant webhook. In [ESPNetLink Tracker](https://github.com/afield0/ha-espnetlink#remote-settings), open **Configure** for the vehicle. Paste the complete 130-character public key into **Settings → Vehicle Tracking → HA public key** over a trusted local connection. Submit and reboot once. Keep the existing URL and TLS certificate set. This public key is separate from the TLS client certificate.

After a paired check-in, HA can return a tracking policy in the same HTTPS response. A sleeping tracker checks at its next scheduled or motion wake. A change triggers an acknowledgement report on the next tracking tick, before automatic sleep. No additional connection to the vehicle or polling timer is needed. Retry happens on the next check-in if delivery fails.

The tracker saves the policy in NVS for that public key. The web form continues to show the local baseline. Once HA has applied a policy it takes precedence over those local fields. Clear the public key and reboot to use only local settings. Reusing the same key can restore the last saved policy. With a new key, the device starts from local settings. Leave the field blank for telemetry only.

## ET3 wire format

The optional JSON array `status.rc` in both full and changed reports contains two strings followed by 16 unsigned integers. The first string is the first 16 lowercase hex characters after the public key's 04 prefix. The second is a fresh random 16-byte challenge encoded as 32 lowercase hex characters. The integers describe the installed policy. The one-shot hold field is zero in reports.

| Index within the 16 integers | Value |
| --- | --- |
| 0 | Revision, initially 0, strictly increasing uint32 |
| 1 | Base mode, 0 custom, 1 normal, 2 battery saver, 3 armed |
| 2, 3 | Automatic sleep and wake on bump flags |
| 4 | Bump threshold, 4–995 mg |
| 5, 6 | Quiet time 1–120 minutes and parked interval 5–1440 minutes |
| 7 | Moving interval in seconds |
| 8, 9 | Medium speed threshold and interval in seconds |
| 10, 11 | High speed threshold and interval in seconds |
| 12, 13 | Temporary mode and UTC expiration in Unix seconds. Both zero when inactive. Mode 4 is recovery and 5 is maintenance. |
| 14 | One-shot 30 minute awake hold flag |
| 15 | Threshold units, 0 mph or 1 km/h |

Moving intervals range from 5 to 3600 seconds and cannot increase with speed. The medium threshold ranges from 4 mph or 5 km/h to 500. High must exceed medium and cannot exceed 600. Temporary modes require a clock and expire within 24 hours. A monotonic timer also bounds a running override. On reboot the base policy applies until UTC is available. A hold ends on reboot.

HA normally returns HTTP 204. An update uses HTTP 200 with a plain ASCII body of at most 384 bytes and no trailing newline.

```text
ET3:<12-hex-device-id>:<challenge>:<16-comma-separated-decimal-integers>:<signature>
```

The signature covers every byte preceding the final colon. It uses ECDSA P-256 with SHA-256, encoded as 64 lowercase hex digits for each of r and s, concatenated. The pinned public key is the uncompressed SEC1 point in lowercase hex. The short key identifier only helps HA select a reply. The tracker verifies against the entire pinned key. It rejects stale revisions, mismatched challenges or device IDs, invalid policies and invalid signatures. It commits to NVS before activating a change. Webhook URLs, network access, certificates, firmware and arbitrary commands are outside this format.

Protect the webhook secret and enforce HTTPS and client authentication at the edge. Response signing authenticates commands only. HA trusts the incoming telemetry for acknowledgements. Protect HA storage and backups, which contain the signing key.
