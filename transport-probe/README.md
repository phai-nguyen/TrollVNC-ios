# V9-P — Foreground synthetic AVC transport probe

Approved project direction: test transfer between own iPhone 8 Plus and iPhone 12 Pro Max after successful independent encoder V8.2 and decoder v0.1.4. This is a deliberately separate normal iOS app, not a modification to the privileged V8.2 daemon. No screen capture, input injection, background sharing, or recording. Existing RFB unchanged. The app only reads the bundled synthetic fixture. Separate bundle ID permits both apps to coexist. The receiver counterpart must be built before a transfer can be tested.

## Transport choice

MultipeerConnectivity, MCEncryptionRequired, native browser for sender selection, receiver explicitly accepts invitation; no unattended pairing. Framework chooses local transport (Wi-Fi or peer-to-peer/Bluetooth); both devices should be on same trusted Wi-Fi for testing, actual physical link is not proven. No public port, no custom authentication claims: peer identities selected/approved through UI, encryption is required, no independent certificate pinning. Synthetic content only. Sender starts manually after browser closes and exactly one peer connected; stops on background, user stop, disconnection, send error or ACK timeout. Single outstanding packet, 5-second ACK timeout, at most 30fps, 120 frames. ACK measures round-trip plus receiver processing, not end-to-end screen latency.

## Test message format

Service type tvnc-v9-probe. Big-endian unsigned 32-bit fields. This format is exclusively for the bounded synthetic test fixture. Config message TV9C + seq=0 + width=628 + height=1116 + fps=30 + count=120 + SPS length/data + PPS length/data. Frame message TV9F + seq=1..120 + AU length/data (four-byte AVCC NAL lengths). Each frame <=2 MiB, parameter set <=64 KiB. First frame must contain IDR. Receiver counterpart validates dimensions, sequence, bounds and format, and only ACKs after accepting/decoding that sample. ACK message TV9A + sequence, exactly 8 bytes. Sender logs total acknowledged, app payload bytes, elapsed and ACK timing; not wire bitrate. No actual remote capture is wired to this protocol. Receiver should advertise only while user opens its test screen, explicitly approve invitation, display test preview, stop on background or cancel, and avoid accepting any other command. Both apps must be foreground.

## Build

The CI workflow generates the same TVP1 AVC pack used by Receiver v0.1.4, removes redundant MP4 from this app, builds unsigned ARM64 IPA using XcodeGen and Xcode 16.4, verifies resource and archive. No TIPA changes to V8.2. Build and runtime still unverified at commit time.
