# V8 H.264 Encoder Probe

Development-only test on the existing TrollVNC RFB capture path. Start an ordinary authenticated VNC session, use the screen for 20 seconds and inspect trollvnc-stderr.log. The probe starts on the first eligible changed framebuffer per server process. It stops after 120 submissions or 20 seconds (worker drain can extend wall time), or on encoder failure. Restart server to repeat. Dimensions must be even and <=1920 on each axis. Recommended RFB scale 0.5 / 30 fps (628 x 1116 portrait).

Require hardware encoder via VideoToolbox; query hardware property and encoder ID after first output of each new session. If query is unavailable, hardwareConfirmed remains false; do not infer hardware from output alone. BGRA input, private IOSurface-backed buffer, one in-flight frame, synchronous drain on a serial worker, 3 Mbps target, H.264 baseline, realtime, no frame reordering. No additional listener, network transport, recording or encoded payload logging. Existing RFB and input unchanged. BGRA rather than explicit NV12 conversion and per-frame allocation rather than a reusable pool are deliberate initial probe simplifications. Changed-frame capture and per-frame drain mean this is not a sustained-stream benchmark. Reported bitrate/FPS use elapsed probe time, including idle gaps. No end-to-end latency claim.

Log markers: V8 H264 BEGIN, create, property, prepare, hardware, frame, SUMMARY. For a successful probe require nonzero encoded frames, hardwareConfirmed=1, no encode failure, and continued RFB responsiveness. Keep V7 package for rollback.


## V8.1 SDK compatibility fix (2026-12-06)

V8 CI run 47577231939 failed because the Theos iPhoneOS16.5 header places both RequireHardwareAcceleratedVideoEncoder and UsingHardwareAcceleratedVideoEncoder in a #if !TARGET_OS_IPHONE block. V8.1 uses the iOS-available VTCopyVideoEncoderList API instead. Select an AVC encoder only if its IsHardwareAccelerated value is explicitly CFBoolean true, pass its exact EncoderID to VTCompressionSessionCreate, and verify the session's returned EncoderID matches. If the list lacks hardware flags, or no matching encoder exists, stop the probe without software fallback. If the session ID cannot be queried, report hardwareConfirmed=0, not a false PASS. Hardware flag availability on A11/iOS 15.6.1 is a runtime question. Other probe limits and RFB remain unchanged. Log prefix V8.1 H264.


## V8.2 compatibility probe (2026-12-08)

Device log trollvnc-stderr(4).log: V8.1 list status=0 count=8, Apple encoder com.apple.videotoolbox.videoencoder.h264 hardwareFlag=missing; summary submitted=0 encoded=0 elapsed=0.008s. V8.2 still prefers explicitly hardware-flagged AVC encoders, but permits a bounded experiment with that exact listed Apple AVC ID when the hardware flag is unknown. Explicit false flags are excluded. Hardware confirmation requires both an explicit true flag and matching session ID; otherwise hardware=unknown. Inspect SPS/PPS types and NAL length in format description, not video bytes. Process CPU is whole server process (including RFB), percent of one core, not encoder-only. Same limits 120 submits or 20 seconds; no transport or recording; RFB unchanged. Runtime success still unverified. Restart server for repeat.
