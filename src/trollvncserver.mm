/*
 This file is part of TrollVNC
 Copyright (c) 2025 82Flex <82flex@gmail.com> and contributors

 This program is free software; you can redistribute it and/or modify
 it under the terms of the GNU General Public License version 2
 as published by the Free Software Foundation.

 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with this program. If not, see <https://www.gnu.org/licenses/>.
*/

#if !__has_feature(objc_arc)
#warning This file must be compiled with ARC. Use -fobjc-arc flag.
#endif

#import <Accelerate/Accelerate.h>
#import <Foundation/Foundation.h>
#if defined(TV106_RFB_H264)
#import <UIKit/UIDevice.h>
#endif

#import <arpa/inet.h>
#import <atomic>
#import <climits>
#import <cstdio>
#import <cstdlib>
#import <cstring>
#import <errno.h>
#import <fcntl.h>
#import <mach-o/dyld.h>
#import <netinet/in.h>
#import <netinet/tcp.h>
#import <pthread.h>
#import <rfb/keysym.h>
#import <rfb/rfb.h>
#if defined(TV106_RFB_H264)
extern "C" {
#include <rfb/rfbregion.h>
}
#endif
#import <string>
#import <sys/socket.h>
#import <sys/sysctl.h>
#import <time.h>
#import <unistd.h>
#import <vector>

#import "BulletinManager.h"
#import "ClipboardManager.h"
#import "Control.h"
#import "FBSOrientationObserver.h"
#import "IOKitSPI.h"
#import "Logging.h"
#import "PSAssistiveTouchSettingsDetail.h"
#import "STHIDEventGenerator.h"
#import "ScreenCapturer.h"
#ifdef THEBOOTSTRAP
#import "H264EncoderProbe.h"
#endif

#define LocalizedString(key, comment, bundle, table)                                                                   \
    (NSLocalizedStringFromTableInBundle((key), (table), (bundle), (comment)) ?: (key))

#define TVPrintError(fmt, ...)                                                                                         \
    do {                                                                                                               \
        fprintf(stderr, fmt "\r\n", ##__VA_ARGS__);                                                                    \
    } while (0)

#pragma mark - Options

int gOrientationFixQuad = 0; // 0=0°, 1=90°CW, 2=180°, 3=270°CW

static BOOL gEnabled = YES;
#ifdef THEBOOTSTRAP
static NSString *gApplyGeneration = nil;
#endif
static int gPort = 5901;
static int gTvCtlPort = 0;        // port for control connections (0 = disabled)
static NSString *gBindHost = nil; // optional bind address from CLI/config
static NSString *gDesktopName = @"TrollVNC";
static BOOL gViewOnly = NO;
static double gKeepAliveSec = 0.0; // 15..86400
static BOOL gClipboardEnabled = YES;
static BOOL gIsDaemonMode = NO; // set when launched with -daemon

static double gScale = 1.0; // 0 < scale <= 1.0, 1.0 = no scaling
// Preferred frame rate range (0 = unspecified)
static int gFpsMin = 0;
static int gFpsPref = 0;
static int gFpsMax = 0;
static BOOL gH264LowDelay = NO;
#if defined(TV106_RFB_H264)
#include "TV123Native.h"
#include "TV117Rate.h"
static int gNativeMode = TV123Native;
static unsigned gH264TargetBps = TV117FullRate;
static BOOL gH264FastScale = YES;
static BOOL gH264AdaptiveBitrate = YES, gH264MetalHalf = YES;
#endif

// Wheel scroll coalescing state (async, non-blocking)
static double gWheelStepPx = 48.0;        // base pixels per wheel tick (lower = slower)
static double gWheelMaxStepPx = 192.0;    // base max distance per flush (pre-clamp)
static double gWheelCoalesceSec = 0.03;   // coalescing window
static double gWheelAbsClampFactor = 2.5; // absolute clamp = factor * gWheelMaxStepPx
static double gWheelAmpCoeff = 0.18;      // velocity amplification coefficient
static double gWheelAmpCap = 0.75;        // max extra amplification (0..1)
static double gWheelMinTakeRatio = 0.35;  // minimum take distance vs step size
static double gWheelDurBase = 0.05;       // duration base seconds
static double gWheelDurK = 0.00016;       // duration factor applied to sqrt(distance)
static double gWheelDurMin = 0.05;        // duration clamp min
static double gWheelDurMax = 0.14;        // duration clamp max
static BOOL gWheelNaturalDir = NO;        // natural scroll direction (invert delta)

// Modifier mapping scheme: 0 = standard (Alt->Option, Meta/Super->Command), 1 = Alt-as-Command
static int gModMapScheme = 0;
static BOOL gAutoAssistEnabled = NO;
static BOOL gCursorEnabled = NO;
static BOOL gKeyEventLogging = NO;
static BOOL gOrientationSyncEnabled = YES;

// Classic VNC authentication
static char **gAuthPasswdVec = NULL;        // owns the vector
static char *gAuthPasswdStr = NULL;         // owns the duplicated password string
static char *gAuthViewOnlyPasswdStr = NULL; // optional view-only password string

// HTTP server (LibVNCServer built-in web client)
static int gHttpPort = 0;
static char *gHttpDirOverride = NULL;
static char *gSslCertPath = NULL;
static char *gSslKeyPath = NULL;

// Bonjour / mDNS Auto-Discovery
static BOOL gBonjourEnabled = YES; // publish _rfb._tcp (and optional _http._tcp)

// TightVNC 1.x file transfer extension (deprecated)
static BOOL gFileTransferEnabled = NO;

// UltraVNC repeater
static int gRepeaterMode = 0; // 0: disabled, 1: viewer, 2: repeater
static char *gRepeaterHost = NULL;
static int gRepeaterPort = 5500;
static int gRepeaterId = 12345679;

// User notifications
static BOOL gUserClientNotifsEnabled = YES;
static BOOL gUserSingleNotifsEnabled = YES;

// Blocked hosts (temporary blacklist)
static NSMutableSet<NSString *> *gBlockedHosts = nil;

typedef NS_ENUM(uint8_t, TVBindHostKind) {
    kTVBindHostKindNone = 0,
    kTVBindHostKindIPv4,
    kTVBindHostKindIPv6,
    kTVBindHostKindInvalid,
};

static TVBindHostKind tvClassifyBindHost(NSString *host, in_addr_t *outIPv4, struct in6_addr *outIPv6) {
    if (outIPv4)
        *outIPv4 = 0;
    if (outIPv6)
        memset(outIPv6, 0, sizeof(*outIPv6));

    if (!host || host.length == 0)
        return kTVBindHostKindNone;

    const char *cstr = [host UTF8String];
    if (!cstr || *cstr == '\0')
        return kTVBindHostKindNone;

    struct in_addr v4;
    if (inet_pton(AF_INET, cstr, &v4) == 1) {
        if (outIPv4)
            *outIPv4 = v4.s_addr;
        return kTVBindHostKindIPv4;
    }

    char addrBuf[INET6_ADDRSTRLEN + 1];
    const char *pct = strchr(cstr, '%');
    size_t copyLen = pct ? (size_t)(pct - cstr) : strlen(cstr);
    if (copyLen >= sizeof(addrBuf))
        copyLen = sizeof(addrBuf) - 1;
    memcpy(addrBuf, cstr, copyLen);
    addrBuf[copyLen] = '\0';

    struct in6_addr v6;
    if (inet_pton(AF_INET6, addrBuf, &v6) == 1) {
        if (outIPv6)
            *outIPv6 = v6;
        return kTVBindHostKindIPv6;
    }

    return kTVBindHostKindInvalid;
}

NS_INLINE BOOL isRepeaterEnabled(void) {
    return gRepeaterMode > 0 && gRepeaterHost != NULL && gRepeaterHost[0] != '\0' && gRepeaterPort > 0;
}

#pragma mark - Bundle

static NSString *tvExecutablePath(void) {
    static NSString *sPath = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        // Resolve executable path
        uint32_t sz = 0;
        _NSGetExecutablePath(NULL, &sz); // query size
        char *exeBuf = (char *)malloc(sz > 0 ? sz : PATH_MAX);
        if (!exeBuf)
            return;
        if (_NSGetExecutablePath(exeBuf, &sz) != 0) {
            // Fallback: leave exeBuf as-is
        }

        // Canonicalize
        char realBuf[PATH_MAX];
        const char *exePath = realpath(exeBuf, realBuf) ? realBuf : exeBuf;
        NSString *exe = [NSString stringWithUTF8String:exePath ? exePath : ""];
        free(exeBuf);

        sPath = exe ?: [[NSProcessInfo processInfo] arguments][0];
    });
    return sPath;
}

static NSBundle *tvResourceBundle(void) {
    static NSBundle *sBundle = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
#ifdef THEBOOTSTRAP
        NSString *exe = tvExecutablePath();
        NSString *dir = [exe stringByDeletingLastPathComponent];
        NSBundle *mainBundle = [NSBundle bundleWithPath:dir];
        if (!mainBundle)
            return;

        NSString *resPath = [mainBundle pathForResource:@"TrollVNCPrefs" ofType:@"bundle"];
        NSBundle *resBundle = resPath ? [NSBundle bundleWithPath:resPath] : nil;
        if (!resBundle)
            return;

        sBundle = resBundle;
#else
        NSString *exe = tvExecutablePath();
        NSString *exeDir = [exe stringByDeletingLastPathComponent];
        NSString *resRel = @"../../Library/PreferenceBundles/TrollVNCPrefs.bundle";
        NSString *resPath = [[exeDir stringByAppendingPathComponent:resRel] stringByStandardizingPath];
        NSBundle *resBundle = resPath ? [NSBundle bundleWithPath:resPath] : nil;
        if (!resBundle)
            return;

        sBundle = resBundle;
#endif
    });
    return sBundle;
}

static NSBundle *tvLocalizationBundle(void) {
    static NSBundle *sBundle = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        NSBundle *resBundle = tvResourceBundle();

        NSArray<NSString *> *languages =
            [[NSUserDefaults standardUserDefaults] stringArrayForKey:@"AppleLanguages"] ?: @[@"en"];

        NSString *localizablePath = nil;
        for (NSString *localization in [NSBundle preferredLocalizationsFromArray:[resBundle localizations]
                                                                  forPreferences:languages]) {
            localizablePath = [resBundle pathForResource:@"Localizable"
                                                  ofType:@"strings"
                                             inDirectory:nil
                                         forLocalization:localization];
            if (localizablePath && localizablePath.length > 0)
                break;
        }

        NSString *lprojPath = [localizablePath stringByDeletingLastPathComponent];
        if (lprojPath && lprojPath.length > 0) {
            resBundle = [NSBundle bundleWithPath:lprojPath];
        }

        sBundle = resBundle;
    });
    return sBundle;
}

#pragma mark - Command-Line Parsing

/* clangd behavior workarounds */
#define STRINGIFY(x) #x
#define EXPAND_AND_STRINGIFY(x) STRINGIFY(x)
#define MYSTRINGIFY(x)                                                                                                 \
    ^{                                                                                                                 \
        NSString *str = [NSString stringWithUTF8String:EXPAND_AND_STRINGIFY(x)];                                       \
        if ([str hasPrefix:@"\""])                                                                                     \
            str = [str substringFromIndex:1];                                                                          \
        if ([str hasSuffix:@"\""])                                                                                     \
            str = [str substringToIndex:str.length - 1];                                                               \
        return strdup([str UTF8String]);                                                                               \
    }()

static void printUsageAndExit(const char *prog) {
    // Compact, grouped usage for quick reference. See README for detailed explanations.
    static const char *sPackageScheme = MYSTRINGIFY(THEOS_PACKAGE_SCHEME);
    static const char *sPackageVersion = MYSTRINGIFY(PACKAGE_VERSION);

    fprintf(stderr, "TrollVNC (%s) v%s\n", sPackageScheme, sPackageVersion);
    fprintf(stderr, "Usage: %s [-p port] [-n name] [options]\n\n", prog);

    fprintf(stderr, "Basic:\n");
    fprintf(stderr, "  -b host    Bind host address (IPv4/IPv6 literal, default to all)\n");
    fprintf(stderr, "  -p port    VNC TCP port (default: %d)\n", gPort);
    fprintf(stderr, "  -c port    Client management TCP port (0=off, default: 0)\n");
    fprintf(stderr, "  -n name    Desktop name (default: %s)\n", [gDesktopName UTF8String]);
    fprintf(stderr, "  -v         View-only (ignore input)\n");
    fprintf(stderr, "  -A sec     Keep-alive interval to prevent sleep; only when clients > 0 (15..86400, 0=off)\n\n");

    fprintf(stderr, "Display/Perf:\n");
    fprintf(stderr, "  -s scale   Output scale 0<s<=1 (default: %.2f)\n", gScale);
    fprintf(stderr, "  -F spec    Frame rate: fps | min-max | min:pref:max\n\n");

    fprintf(stderr, "Scroll/Input:\n");
    fprintf(stderr, "  -W px      Wheel step in pixels (0=disable, default: %.0f)\n", gWheelStepPx);
    fprintf(stderr,
            "  -w k=v,.. Wheel tuning keys: step,coalesce,max,clamp,amp,cap,minratio,durbase,durk,durmin,durmax\n");
    fprintf(stderr, "  -N         Natural scroll direction (invert wheel)\n");
    fprintf(stderr, "  -M scheme  Modifier mapping: std|altcmd (default: std)\n");
    fprintf(stderr, "  -K         Log keyboard events to stderr\n\n");

    fprintf(stderr, "HTTP/WebSockets:\n");
    fprintf(stderr, "  -H port    Enable built-in HTTP server on port (0=off, default: 0)\n");
    fprintf(stderr, "  -D path    Absolute path for HTTP document root\n");
    fprintf(stderr, "  -e file    Path to SSL certificate file\n");
    fprintf(stderr, "  -k file    Path to SSL private key file\n\n");

    fprintf(stderr, "Bonjour/mDNS:\n");
    fprintf(stderr, "  -B on|off  Advertise on local network via Bonjour (_rfb._tcp, _http._tcp) (default: on)\n\n");

    fprintf(stderr, "Accessibility:\n");
    fprintf(stderr, "  -O on|off  Observe iOS interface orientation and sync (default: on)\n");
    fprintf(stderr, "  -E on|off  Enable AssistiveTouch auto-activation (default: off)\n");
    fprintf(stderr, "  -U on|off  Enable server-side cursor X (default: off)\n\n");

    fprintf(stderr, "Notifications:\n");
    fprintf(stderr, "  -i on|off  Single notification when first client connects (default: on)\n");
    fprintf(stderr, "  -I on|off  User notifications for client connect/disconnect (default: on)\n\n");

    fprintf(stderr, "Extensions:\n");
    fprintf(stderr, "  -C on|off  Clipboard sync (default: on)\n");
    fprintf(stderr, "  -T on|off  File transfer (default: off)\n\n");

#if DEBUG
    fprintf(stderr, "Logging:\n");
    fprintf(stderr, "  -V         Enable verbose logging\n\n");
#endif

    fprintf(stderr, "Help:\n");
    fprintf(stderr, "  -h         Show this help message\n\n");

    fprintf(stderr, "Reverse Connection:\n");
    fprintf(stderr, "  %s -reverse host:port [options]\n", prog);
    fprintf(stderr, "  %s -repeater id host:port [options]\n\n", prog);

    fprintf(stderr, "Environment:\n");
    fprintf(
        stderr,
        "  TROLLVNC_PASSWORD                 Classic VNC password (enables VNC auth when set; first 8 chars used)\n");
    fprintf(stderr,
            "  TROLLVNC_VIEWONLY_PASSWORD        View-only password; passwords stored as [full..., view-only...]\n");
    fprintf(stderr, "  TROLLVNC_REPEATER_RETRY_INTERVAL  Repeater retry interval (default: 0)\n\n");

    exit(EXIT_SUCCESS);
}

static void parseWheelOptions(const char *spec) {
    if (!spec)
        return;
    char *dup = strdup(spec);
    if (!dup)
        return;
    char *saveptr = NULL;
    for (char *tok = strtok_r(dup, ",", &saveptr); tok; tok = strtok_r(NULL, ",", &saveptr)) {
        char *eq = strchr(tok, '=');
        if (!eq)
            continue;
        *eq = '\0';
        const char *key = tok;
        const char *val = eq + 1;
        double d = strtod(val, NULL);
        if (strcmp(key, "step") == 0) {
            if (d > 0)
                gWheelStepPx = d;
            TVLog(@"Wheel tuning: step=%g", gWheelStepPx);
        } else if (strcmp(key, "coalesce") == 0) {
            if (d >= 0 && d <= 0.5)
                gWheelCoalesceSec = d;
            TVLog(@"Wheel tuning: coalesce=%g", gWheelCoalesceSec);
        } else if (strcmp(key, "max") == 0) {
            if (d > 0)
                gWheelMaxStepPx = d;
            TVLog(@"Wheel tuning: max=%g", gWheelMaxStepPx);
        } else if (strcmp(key, "clamp") == 0) {
            if (d >= 1.0 && d <= 10.0)
                gWheelAbsClampFactor = d;
            TVLog(@"Wheel tuning: clamp=%g", gWheelAbsClampFactor);
        } else if (strcmp(key, "amp") == 0) {
            if (d >= 0.0 && d <= 5.0)
                gWheelAmpCoeff = d;
            TVLog(@"Wheel tuning: amp=%g", gWheelAmpCoeff);
        } else if (strcmp(key, "cap") == 0) {
            if (d >= 0.0 && d <= 2.0)
                gWheelAmpCap = d;
            TVLog(@"Wheel tuning: cap=%g", gWheelAmpCap);
        } else if (strcmp(key, "minratio") == 0) {
            if (d >= 0.0 && d <= 2.0)
                gWheelMinTakeRatio = d;
            TVLog(@"Wheel tuning: minratio=%g", gWheelMinTakeRatio);
        } else if (strcmp(key, "durbase") == 0) {
            if (d >= 0.0 && d <= 1.0)
                gWheelDurBase = d;
            TVLog(@"Wheel tuning: durbase=%g", gWheelDurBase);
        } else if (strcmp(key, "durk") == 0) {
            if (d >= 0.0 && d <= 1.0)
                gWheelDurK = d;
            TVLog(@"Wheel tuning: durk=%g", gWheelDurK);
        } else if (strcmp(key, "durmin") == 0) {
            if (d >= 0.0 && d <= 1.0)
                gWheelDurMin = d;
            TVLog(@"Wheel tuning: durmin=%g", gWheelDurMin);
        } else if (strcmp(key, "durmax") == 0) {
            if (d >= 0.0 && d <= 2.0)
                gWheelDurMax = d;
            TVLog(@"Wheel tuning: durmax=%g", gWheelDurMax);
        } else if (strcmp(key, "natural") == 0) {
            gWheelNaturalDir = (d != 0.0);
            TVLog(@"Wheel tuning: natural=%@", gWheelNaturalDir ? @"YES" : @"NO");
        }
    }
    free(dup);
}

static void parseDaemonOptions(void) {
    NSDictionary *prefs = nil;

    if (!prefs) {
        NSBundle *resBundle = tvResourceBundle();
        NSString *presetPath = [resBundle pathForResource:@"Managed" ofType:@"plist"];
        if (presetPath) {
            prefs = [NSDictionary dictionaryWithContentsOfFile:presetPath];
        }
    }

    if (!prefs) {
#ifdef THEBOOTSTRAP
        CFPreferencesAppSynchronize(CFSTR("com.82flex.trollvnc"));
#endif
        prefs = [[NSUserDefaults standardUserDefaults] persistentDomainForName:@"com.82flex.trollvnc"];
#ifdef THEBOOTSTRAP
        if (!prefs.count) {
            CFDictionaryRef values = CFPreferencesCopyMultiple(NULL, CFSTR("com.82flex.trollvnc"),
                                                               kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
            prefs = CFBridgingRelease(values);
        }
#endif
    }

#if TARGET_IPHONE_SIMULATOR
    if (!prefs) {
        const char *sandboxPath = getenv("TROLLVNC_SANDBOX_PATH");
        if (sandboxPath && sandboxPath[0] != '\0') {
            NSString *sandbox = [NSString stringWithUTF8String:sandboxPath];
            NSString *plistPath =
                [sandbox stringByAppendingPathComponent:@"Library/Preferences/com.82flex.trollvnc.plist"];
            prefs = [NSDictionary dictionaryWithContentsOfFile:plistPath];
            if (prefs) {
                TVLog(@"-daemon: loaded simulator preferences from %@", plistPath);
            }
        }
    }
#endif

    if (!prefs.count) {
        TVLog(@"-daemon: no preferences found for domain com.82flex.trollvnc");
#ifdef THEBOOTSTRAP
        gEnabled = NO;
        TVLog(@"V7 Apply: preferences unavailable; VNC/HTTP disabled until configuration is saved");
#endif
        return;
    }
#ifdef THEBOOTSTRAP
    id generation = prefs[@"ApplyGeneration"];
    if ([generation isKindOfClass:NSString.class] && [[NSUUID alloc] initWithUUIDString:generation]) {
        gApplyGeneration = generation;
    }
    TVLog(@"V7 Apply: loaded preferences generation=%@", gApplyGeneration ?: @"none");
#endif

    // Strings
    NSString *desktopName = [prefs objectForKey:@"DesktopName"];
    if ([desktopName isKindOfClass:[NSString class]] && desktopName.length > 0) {
        gDesktopName = desktopName;
    } else if (desktopName) {
        TVLog(@"-daemon: DesktopName is empty; using default '%@'", gDesktopName);
    }

    NSString *bindHost = [prefs objectForKey:@"BindHost"];
    if ([bindHost isKindOfClass:[NSString class]]) {
        if (bindHost.length > 0) {
            gBindHost = bindHost;
            TVLog(@"-daemon: BindHost=%@", gBindHost);
        } else {
            gBindHost = nil;
            TVLog(@"-daemon: BindHost empty; cleared to default (any)");
        }
    }

    // Numbers
    NSNumber *portN = [prefs objectForKey:@"Port"];
    if ([portN isKindOfClass:[NSNumber class]] || [portN isKindOfClass:[NSString class]]) {
        int v = portN.intValue;
        if (v < 1024 || v > 65535) {
            // Privileged or invalid -> fallback to default 5901
            TVLog(@"-daemon: invalid TCP Port=%d; using default 5901", v);
            gPort = 5901;
        } else {
            gPort = v;
        }
    }

    NSNumber *keepAliveN = [prefs objectForKey:@"KeepAliveSec"];
    if ([keepAliveN isKindOfClass:[NSNumber class]]) {
        double v = keepAliveN.doubleValue;
        if (v < 0.0) {
            TVLog(@"-daemon: KeepAliveSec < 0; set to 0");
            v = 0.0;
        } else if (v > 0.0 && v < 15.0) {
            TVLog(@"-daemon: KeepAliveSec < 15; treated as 0 (off)");
            v = 0.0;
        } else if (v > 300.0) {
            TVLog(@"-daemon: KeepAliveSec > 300; clamped to 300");
            v = 300.0;
        }
        gKeepAliveSec = v;
    }

    NSNumber *scaleN = [prefs objectForKey:@"Scale"];
    if ([scaleN isKindOfClass:[NSNumber class]]) {
        double v = scaleN.doubleValue;
        if (v <= 0.0 || v > 1.0) {
            TVLog(@"-daemon: invalid Scale=%.3f; clamped to [0.1..1.0]", v);
        }
        if (v < 0.1)
            v = 0.1;
        if (v > 1.0)
            v = 1.0;
        gScale = v;
    }

    NSNumber *wheelPxN = [prefs objectForKey:@"WheelStepPx"];
    if ([wheelPxN isKindOfClass:[NSNumber class]]) {
        double v = wheelPxN.doubleValue;
        if (v == 0.0) {
            gWheelStepPx = 0.0;
            gWheelMaxStepPx = 0.0;
            TVLog(@"-daemon: Wheel emulation disabled (step=0)");
        } else {
            if (v <= 4.0) {
                TVLog(@"-daemon: WheelStepPx <= 4; raised to 5");
                v = 5.0;
            }
            if (v > 1000.0) {
                TVLog(@"-daemon: WheelStepPx > 1000; clamped to 1000");
                v = 1000.0;
            }
            gWheelStepPx = v;
            gWheelMaxStepPx = fmax(2.0 * gWheelStepPx, 96.0) * 1.0;
        }
    }

    NSNumber *httpPortN = [prefs objectForKey:@"HttpPort"];
    if ([httpPortN isKindOfClass:[NSNumber class]] || [httpPortN isKindOfClass:[NSString class]]) {
        int v = httpPortN.intValue;
        if (v == 0) {
            gHttpPort = 0; // disabled
        } else if (v < 0 || v > 65535 || v < 1024) {
            TVLog(@"-daemon: invalid HTTP Port=%d; using default 0 (disabled)", v);
            gHttpPort = 0;
        } else {
            gHttpPort = v;
        }
    }

    // Booleans
    NSNumber *enableN = [prefs objectForKey:@"Enabled"];
    if ([enableN isKindOfClass:[NSNumber class]])
        gEnabled = enableN.boolValue;
    NSNumber *clipN = [prefs objectForKey:@"ClipboardEnabled"];
    if ([clipN isKindOfClass:[NSNumber class]])
        gClipboardEnabled = clipN.boolValue;
    NSNumber *viewOnlyN = [prefs objectForKey:@"ViewOnly"];
    if ([viewOnlyN isKindOfClass:[NSNumber class]])
        gViewOnly = viewOnlyN.boolValue;
    NSNumber *orientN = [prefs objectForKey:@"OrientationSync"];
    if ([orientN isKindOfClass:[NSNumber class]])
        gOrientationSyncEnabled = orientN.boolValue;
    NSNumber *orientFixN = [prefs objectForKey:@"OrientationPadFix"];
    if ([orientFixN isKindOfClass:[NSNumber class]]) {
        int v = orientFixN.intValue;
        gOrientationFixQuad = (v >= 0 && v <= 3) ? v : 0;
    }
    NSNumber *naturalN = [prefs objectForKey:@"NaturalScroll"];
    if ([naturalN isKindOfClass:[NSNumber class]])
        gWheelNaturalDir = naturalN.boolValue;
    NSNumber *cursorN = [prefs objectForKey:@"ServerCursor"];
    if ([cursorN isKindOfClass:[NSNumber class]])
        gCursorEnabled = cursorN.boolValue;
    NSNumber *keyLogN = [prefs objectForKey:@"KeyLogging"];
    if ([keyLogN isKindOfClass:[NSNumber class]])
        gKeyEventLogging = keyLogN.boolValue;
    NSNumber *assistN = [prefs objectForKey:@"AutoAssistEnabled"];
    if ([assistN isKindOfClass:[NSNumber class]])
        gAutoAssistEnabled = assistN.boolValue;
    NSNumber *bonjourN = [prefs objectForKey:@"BonjourEnabled"];
    if ([bonjourN isKindOfClass:[NSNumber class]])
        gBonjourEnabled = bonjourN.boolValue;
    NSNumber *fileN = [prefs objectForKey:@"FileTransferEnabled"];
    if ([fileN isKindOfClass:[NSNumber class]])
        gFileTransferEnabled = fileN.boolValue;
    NSNumber *singleNotifN = [prefs objectForKey:@"SingleNotifEnabled"];
    if ([singleNotifN isKindOfClass:[NSNumber class]])
        gUserSingleNotifsEnabled = singleNotifN.boolValue;
    NSNumber *clientNotifsN = [prefs objectForKey:@"ClientNotifsEnabled"];
    if ([clientNotifsN isKindOfClass:[NSNumber class]])
        gUserClientNotifsEnabled = clientNotifsN.boolValue;

    // Modifier mapping
    NSString *modMap = [prefs objectForKey:@"ModifierMap"];
    if ([modMap isKindOfClass:[NSString class]]) {
        if ([modMap isEqualToString:@"altcmd"])
            gModMapScheme = 1;
        else
            gModMapScheme = 0;
    }

    NSNumber *lowDelay = [prefs objectForKey:@"H264LowDelay"];
    if ([lowDelay isKindOfClass:[NSNumber class]])
        gH264LowDelay = lowDelay.boolValue;
#if defined(TV106_RFB_H264)
    NSNumber *nativeMode = [prefs objectForKey:@"H264NativeMode"];
    if ([nativeMode isKindOfClass:[NSNumber class]]) gNativeMode = tv123Mode(nativeMode.intValue);
    NSNumber *metal = [prefs objectForKey:@"H264MetalHalf"];
    if ([metal isKindOfClass:[NSNumber class]]) gH264MetalHalf = metal.boolValue;
    NSNumber *fastScale = [prefs objectForKey:@"H264FastScale"];
    NSNumber *bitrate = [prefs objectForKey:@"H264BitrateMbps"];
    NSNumber *adaptive = [prefs objectForKey:@"H264AdaptiveBitrate"];
    if ([fastScale isKindOfClass:[NSNumber class]]) gH264FastScale = fastScale.boolValue;
    gH264TargetBps = [bitrate isKindOfClass:[NSNumber class]] ? tv127SelectedRate(bitrate.doubleValue) : TV117FullRate;
    if ([adaptive isKindOfClass:[NSNumber class]]) gH264AdaptiveBitrate = adaptive.boolValue;
#endif

    // Frame rate spec (validate and normalize)
    NSString *fpsSpec = [prefs objectForKey:@"FrameRateSpec"];
    if ([fpsSpec isKindOfClass:[NSString class]] && fpsSpec.length > 0) {
        const char *spec = fpsSpec.UTF8String ?: "";
        int minV = 0, prefV = 0, maxV = 0;
        const char *colon1 = strchr(spec, ':');
        const char *dash = strchr(spec, '-');
        if (colon1) {
            long a = strtol(spec, NULL, 10);
            const char *p2 = colon1 + 1;
            const char *colon2 = strchr(p2, ':');
            if (colon2) {
                long b = strtol(p2, NULL, 10);
                long c = strtol(colon2 + 1, NULL, 10);
                minV = (int)a;
                prefV = (int)b;
                maxV = (int)c;
            }
        } else if (dash) {
            long a = strtol(spec, NULL, 10);
            long b = strtol(dash + 1, NULL, 10);
            minV = (int)a;
            prefV = (int)b;
            maxV = (int)b;
        } else {
            long v = strtol(spec, NULL, 10);
            minV = (int)v;
            prefV = (int)v;
            maxV = (int)v;
        }
        // Normalize & validate: allow 0..240 (0 = unspecified)
        if (minV < 0)
            minV = 0;
        if (minV > 240)
            minV = 240;
        if (prefV < 0)
            prefV = 0;
        if (prefV > 240)
            prefV = 240;
        if (maxV < 0)
            maxV = 0;
        if (maxV > 240)
            maxV = 240;
        if (minV > 0 && maxV > 0 && minV > maxV) {
            int tmp = minV;
            minV = maxV;
            maxV = tmp;
        }
        if (prefV > 0) {
            if (minV > 0 && prefV < minV)
                prefV = minV;
            if (maxV > 0 && prefV > maxV)
                prefV = maxV;
        }
        gFpsMin = minV;
        gFpsPref = prefV;
        gFpsMax = maxV;
    }

    // Wheel tuning (advanced)
    NSString *wheelTuning = [prefs objectForKey:@"WheelTuning"];
    if ([wheelTuning isKindOfClass:[NSString class]] && wheelTuning.length > 0) {
        parseWheelOptions(wheelTuning.UTF8String);
    }

    // HTTP dir override and SSL (require absolute paths)
    NSString *httpDir = [prefs objectForKey:@"HttpDir"];
    if ([httpDir isKindOfClass:[NSString class]] && httpDir.length > 0) {
        if (![httpDir hasPrefix:@"/"]) {
            TVLog(@"-daemon: HttpDir must be absolute: %@ (ignored)", httpDir);
        } else {
            gHttpDirOverride = strdup(httpDir.fileSystemRepresentation);
        }
    }
    NSString *sslCert = [prefs objectForKey:@"SslCertFile"];
    if ([sslCert isKindOfClass:[NSString class]] && sslCert.length > 0) {
        if (![sslCert hasPrefix:@"/"]) {
            TVLog(@"-daemon: SslCertFile must be absolute: %@ (ignored)", sslCert);
        } else {
            gSslCertPath = strdup(sslCert.fileSystemRepresentation);
        }
    }
    NSString *sslKey = [prefs objectForKey:@"SslKeyFile"];
    if ([sslKey isKindOfClass:[NSString class]] && sslKey.length > 0) {
        if (![sslKey hasPrefix:@"/"]) {
            TVLog(@"-daemon: SslKeyFile must be absolute: %@ (ignored)", sslKey);
        } else {
            gSslKeyPath = strdup(sslKey.fileSystemRepresentation);
        }
    }

    // Reverse Connection (26.1) from preferences
    // Expected keys (per Root.plist):
    //  - ReverseMode: "viewer" (default) | "repeater"
    //  - ReverseSocket: "host:port" or "[ipv6]:port"
    //  - ReverseRepeaterID: number id (only used when mode=repeater)
    NSString *revMode = [prefs objectForKey:@"ReverseMode"];
    if ([revMode isKindOfClass:[NSString class]]) {
        if ([revMode caseInsensitiveCompare:@"repeater"] == NSOrderedSame) {
            gRepeaterMode = 2;
        } else if ([revMode caseInsensitiveCompare:@"viewer"] == NSOrderedSame) {
            gRepeaterMode = 1;
        } else {
            gRepeaterMode = 0;
        }
    }
    NSString *revSock = [prefs objectForKey:@"ReverseSocket"];
    if ([revSock isKindOfClass:[NSString class]] && revSock.length > 0) {
        const char *hp = revSock.UTF8String;
        const char *hostBegin = hp;
        const char *hostEnd = NULL;
        const char *portStr = NULL;
        if (hp[0] == '[') {
            const char *rb = strchr(hp, ']');
            if (rb && rb[1] == ':') {
                hostBegin = hp + 1;
                hostEnd = rb;
                portStr = rb + 2;
            }
        } else {
            const char *colon = strrchr(hp, ':');
            if (colon && colon != hp && *(colon + 1) != '\0') {
                hostBegin = hp;
                hostEnd = colon;
                portStr = colon + 1;
            }
        }
        if (hostEnd && portStr) {
            long pv = strtol(portStr, NULL, 10);
            if (pv > 0 && pv <= 65535) {
                size_t hostLen = (size_t)(hostEnd - hostBegin);
                if (hostLen > 0) {
                    char *hostDup = (char *)malloc(hostLen + 1);
                    if (hostDup) {
                        memcpy(hostDup, hostBegin, hostLen);
                        hostDup[hostLen] = '\0';
                        if (gRepeaterHost) {
                            free(gRepeaterHost);
                            gRepeaterHost = NULL;
                        }
                        gRepeaterHost = hostDup;
                        gRepeaterPort = (int)pv;
                    }
                }
            } else {
                TVLog(@"-daemon: ReverseSocket port invalid: %ld (ignored)", pv);
            }
        } else {
            TVLog(@"-daemon: ReverseSocket invalid: %@ (expected host:port or [ipv6]:port)", revSock);
        }
    } else {
        // Backward-compat: accept separate ReverseHost/ReversePort if present
        NSString *revHost = [prefs objectForKey:@"ReverseHost"];
        if ([revHost isKindOfClass:[NSString class]] && revHost.length > 0) {
            gRepeaterHost = strdup(revHost.UTF8String);
        }
        NSNumber *revPortN = [prefs objectForKey:@"ReversePort"];
        if ([revPortN isKindOfClass:[NSNumber class]] || [revPortN isKindOfClass:[NSString class]]) {
            int v = revPortN.intValue;
            if (v > 0 && v <= 65535) {
                gRepeaterPort = v;
            }
        }
    }
    NSNumber *revIdN = [prefs objectForKey:@"ReverseRepeaterID"];
    if ([revIdN isKindOfClass:[NSNumber class]] || [revIdN isKindOfClass:[NSString class]]) {
        gRepeaterId = revIdN.intValue;
    }

    // If reverse connection is configured, override mutually exclusive options here in daemon mode
    if (isRepeaterEnabled()) {
        gPort = -1;    // disable local listening
        gHttpPort = 0; // disable HTTP server
        if (gHttpDirOverride) {
            free(gHttpDirOverride);
            gHttpDirOverride = NULL;
        }
        gBonjourEnabled = NO; // disable Bonjour advertisement
        TVLog(@"-daemon: Reverse enabled -> overriding: port=-1, http=0, bonjour=off");
    }

    // Passwords via environment (leveraging existing setupRfbClassicAuthentication).
    // Classic VNC authentication uses only first 8 chars; truncate here for clarity.
    NSString *fullPwd = [prefs objectForKey:@"FullPassword"];
    BOOL hasFullPwd = NO, hasViewPwd = NO;
    if ([fullPwd isKindOfClass:[NSString class]]) {
        NSString *trunc = (fullPwd.length > 8) ? [fullPwd substringToIndex:8] : fullPwd;
        setenv("TROLLVNC_PASSWORD", trunc.UTF8String ?: "", 1);
        hasFullPwd = (trunc.length > 0);
    }
    NSString *viewPwd = [prefs objectForKey:@"ViewOnlyPassword"];
    if ([viewPwd isKindOfClass:[NSString class]]) {
        NSString *trunc = (viewPwd.length > 8) ? [viewPwd substringToIndex:8] : viewPwd;
        setenv("TROLLVNC_VIEWONLY_PASSWORD", trunc.UTF8String ?: "", 1);
        hasViewPwd = (trunc.length > 0);
    }

    // Single-line summary using NSMutableString; include reverse-connection fields and new options
    NSMutableString *cfg = [NSMutableString stringWithFormat:@"-daemon: cfg "];
    [cfg appendFormat:@"name='%@' ", gDesktopName];
    [cfg appendFormat:@"bindHost='%@' ", gBindHost];
    [cfg appendFormat:@"port=%d http=%d ", gPort, gHttpPort];

    // Reverse connection summary
    const char *revModeStr = isRepeaterEnabled() ? (gRepeaterMode == 2 ? "repeater" : "viewer") : "off";
    NSString *revHostStr = gRepeaterHost ? [NSString stringWithUTF8String:gRepeaterHost] : nil;
    [cfg appendFormat:@"reverse=%s host=%@ port=%d id=%d ", revModeStr, revHostStr, gRepeaterPort, gRepeaterId];

    // Core feature flags
    [cfg appendFormat:@"viewOnly=%@ clip=%@ keepAlive=%.0fs ", gViewOnly ? @"YES" : @"NO",
                      gClipboardEnabled ? @"YES" : @"NO", gKeepAliveSec];
    [cfg appendFormat:@"scale=%.2f fps=%d:%d:%d ", gScale, gFpsMin, gFpsPref, gFpsMax];
    [cfg appendFormat:@"cursor=%@ orient=%@ orientFix=%d keylog=%@ ",
                      gCursorEnabled ? @"YES" : @"NO", gOrientationSyncEnabled ? @"YES" : @"NO",
                      gOrientationFixQuad, gKeyEventLogging ? @"YES" : @"NO"];

    // Wheel / input tuning
    [cfg appendFormat:@"wheel=%.1f natural=%@ mod=%s ", gWheelStepPx, gWheelNaturalDir ? @"YES" : @"NO",
                      (gModMapScheme == 1) ? "altcmd" : "std"];

    // Networking / discovery
    [cfg appendFormat:@"bonjour=%@ ", gBonjourEnabled ? @"on" : @"off"];
    [cfg appendFormat:@"fileXfer=%@ ", gFileTransferEnabled ? @"on" : @"off"];

    // Auth and paths
    [cfg appendFormat:@"auth(full=%@,view=%@,8char) ", hasFullPwd ? @"on" : @"off", hasViewPwd ? @"on" : @"off"];
    NSString *dirStr = gHttpDirOverride ? [NSString stringWithUTF8String:gHttpDirOverride] : nil;
    NSString *certStr = gSslCertPath ? [NSString stringWithUTF8String:gSslCertPath] : nil;
    NSString *keyStr = gSslKeyPath ? [NSString stringWithUTF8String:gSslKeyPath] : nil;
    [cfg appendFormat:@"dir=%@ cert=%@ key=%@", dirStr, certStr, keyStr];

    TVLog(@"%@", cfg);
    TVLog(@"-daemon: preferences applied (domain=com.82flex.trollvnc)");
}

static void parseCLI(int argc, const char *argv[]) {
    // Special mode: -daemon reads configuration from NSUserDefaults domain
    // com.82flex.trollvnc and initializes runtime options accordingly.
    BOOL isDaemon = NO;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-daemon") == 0) {
            isDaemon = YES;
            break;
        }
    }
    if (isDaemon) {
        gIsDaemonMode = YES;
        gTvCtlPort = kTvDefaultCtlPort;
        parseDaemonOptions();
        return;
    }

    // Pre-scan for Reverse Connection long options (-reverse, -repeater)
    // Build a filtered argv without these options for getopt handling of the rest.
    std::vector<const char *> __filtered;
    __filtered.reserve((size_t)argc);
    __filtered.push_back(argv[0]);

    BOOL __reverseEnabled = NO;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "-reverse") == 0) {
            if (i + 1 >= argc) {
                TVPrintError("-reverse requires host:port");
                exit(EXIT_FAILURE);
            }

            const char *hp = argv[++i];
            const char *hostBegin = hp;
            const char *hostEnd = NULL;
            const char *portStr = NULL;

            if (hp[0] == '[') {
                const char *rb = strchr(hp, ']');
                if (!rb || rb[1] != ':') {
                    TVPrintError("Invalid -reverse target: %s (expected [host]:port)", hp);
                    exit(EXIT_FAILURE);
                }

                hostBegin = hp + 1;
                hostEnd = rb;
                portStr = rb + 2;
            } else {
                const char *colon = strrchr(hp, ':');
                if (!colon || colon == hp || *(colon + 1) == '\0') {
                    TVPrintError("Invalid -reverse target: %s (expected host:port)", hp);
                    exit(EXIT_FAILURE);
                }

                hostBegin = hp;
                hostEnd = colon;
                portStr = colon + 1;
            }

            int port = (int)strtol(portStr, NULL, 10);
            if (port <= 0 || port > 65535) {
                TVPrintError("Invalid -reverse port: %s", portStr);
                exit(EXIT_FAILURE);
            }

            size_t hostLen = (size_t)(hostEnd - hostBegin);
            if (hostLen == 0) {
                TVPrintError("Invalid -reverse host (empty)");
                exit(EXIT_FAILURE);
            }

            char *hostDup = (char *)malloc(hostLen + 1);
            if (!hostDup) {
                TVPrintError("Out of memory");
                exit(EXIT_FAILURE);
            }

            memcpy(hostDup, hostBegin, hostLen);
            hostDup[hostLen] = '\0';

            if (gRepeaterHost) {
                free(gRepeaterHost);
                gRepeaterHost = NULL;
            }

            gRepeaterMode = 1;
            gRepeaterHost = hostDup;
            gRepeaterPort = port;

            TVLog(@"CLI: Reverse connection to %@:%d", [NSString stringWithUTF8String:gRepeaterHost], gRepeaterPort);

            __reverseEnabled = YES;
            continue; // skip adding this arg
        }
        if (strcmp(arg, "-repeater") == 0) {
            if (i + 2 >= argc) {
                TVPrintError("-repeater requires: id host:port");
                exit(EXIT_FAILURE);
            }

            const char *idStr = argv[++i];
            long repId = strtol(idStr, NULL, 10);
            if (repId < 0 || repId > INT_MAX) {
                TVPrintError("Invalid repeater id: %s", idStr);
                exit(EXIT_FAILURE);
            }

            const char *hp = argv[++i];
            const char *hostBegin = hp;
            const char *hostEnd = NULL;
            const char *portStr = NULL;

            if (hp[0] == '[') {
                const char *rb = strchr(hp, ']');
                if (!rb || rb[1] != ':') {
                    TVPrintError("Invalid -repeater target: %s (expected [host]:port)", hp);
                    exit(EXIT_FAILURE);
                }

                hostBegin = hp + 1;
                hostEnd = rb;
                portStr = rb + 2;
            } else {
                const char *colon = strrchr(hp, ':');
                if (!colon || colon == hp || *(colon + 1) == '\0') {
                    TVPrintError("Invalid -repeater target: %s (expected host:port)", hp);
                    exit(EXIT_FAILURE);
                }

                hostBegin = hp;
                hostEnd = colon;
                portStr = colon + 1;
            }

            int port = (int)strtol(portStr, NULL, 10);
            if (port <= 0 || port > 65535) {
                TVPrintError("Invalid -repeater port: %s", portStr);
                exit(EXIT_FAILURE);
            }

            size_t hostLen = (size_t)(hostEnd - hostBegin);
            if (hostLen == 0) {
                TVPrintError("Invalid -repeater host (empty)");
                exit(EXIT_FAILURE);
            }

            char *hostDup = (char *)malloc(hostLen + 1);
            if (!hostDup) {
                TVPrintError("Out of memory");
                exit(EXIT_FAILURE);
            }

            memcpy(hostDup, hostBegin, hostLen);
            hostDup[hostLen] = '\0';

            if (gRepeaterHost) {
                free(gRepeaterHost);
                gRepeaterHost = NULL;
            }

            gRepeaterMode = 2;
            gRepeaterId = (int)repId;
            gRepeaterHost = hostDup;
            gRepeaterPort = port;

            TVLog(@"CLI: Repeater mode id=%d target=%@:%d", gRepeaterId, [NSString stringWithUTF8String:gRepeaterHost],
                  gRepeaterPort);

            __reverseEnabled = YES;
            continue; // skip adding this arg
        }

        __filtered.push_back(arg);
    }

    // Prepare argv for getopt from filtered vector
    int __argc2 = (int)__filtered.size();
    std::vector<char *> __argv2;
    __argv2.reserve(__filtered.size());
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++11-extensions"
    for (const char *s : __filtered)
        __argv2.push_back(const_cast<char *>(s));
#pragma clang diagnostic pop

    int opt;
    const char *optstr = "p:b:n:vA:c:C:s:F:W:w:NM:KU:O:o:I:i:H:D:e:k:B:T:Vh";
    optind = 1;
    while ((opt = getopt(__argc2, __argv2.data(), optstr)) != -1) {
        switch (opt) {
        case 'b': {
            if (!optarg || !*optarg) {
                TVPrintError("-b requires a non-empty host name or address");
                exit(EXIT_FAILURE);
            }
            gBindHost = [NSString stringWithUTF8String:optarg];
            TVLog(@"CLI: Bind host set to '%@'", gBindHost);
            break;
        }
        case 'p': {
            long port = strtol(optarg, NULL, 10);
            if (port <= 0 || port > 65535) {
                TVPrintError("Invalid port: %s", optarg);
                exit(EXIT_FAILURE);
            }
            gPort = (int)port;
            TVLog(@"CLI: Port set to %d", gPort);
            break;
        }
        case 'n': {
            gDesktopName = [NSString stringWithUTF8String:optarg ?: "TrollVNC"];
            TVLog(@"CLI: Desktop name set to '%@'", gDesktopName);
            break;
        }
        case 'v': {
            gViewOnly = YES;
            TVLog(@"CLI: View-only mode enabled (-v)");
            break;
        }
        case 'A': {
            double sec = strtod(optarg ? optarg : "0", NULL);
            if (sec < 15.0 || sec > 24 * 3600.0) {
                TVPrintError("Invalid keep-alive seconds: %s (expected 15..86400)", optarg);
                exit(EXIT_FAILURE);
            }
            gKeepAliveSec = sec;
            TVLog(@"CLI: KeepAlive interval set to %.3f sec (-A)", gKeepAliveSec);
            break;
        }
        case 'c': {
            long port = strtol(optarg, NULL, 10);
            if (port <= 0 || port > 65535) {
                TVPrintError("Invalid port: %s", optarg);
                exit(EXIT_FAILURE);
            }
            gTvCtlPort = (int)port;
            TVLog(@"CLI: Mgmt port set to %d", gTvCtlPort);
            break;
        }
        case 'C': {
            const char *val = optarg ? optarg : "on";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gClipboardEnabled = YES;
                TVLog(@"CLI: Clipboard sync enabled (-C %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gClipboardEnabled = NO;
                TVLog(@"CLI: Clipboard sync disabled (-C %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -C value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 's': {
            double sc = strtod(optarg, NULL);
            if (!(sc > 0.0 && sc <= 1.0)) {
                TVPrintError("Invalid scale: %s (expected 0 < s <= 1)", optarg);
                exit(EXIT_FAILURE);
            }
            gScale = sc;
            TVLog(@"CLI: Output scale factor set to %.3f", gScale);
            break;
        }
        case 'F': {
            // Accept formats: "fps", "min-max", "min:pref:max"
            const char *spec = optarg ? optarg : "";
            int minV = 0, prefV = 0, maxV = 0;
            if (spec[0] == '\0') {
                break; // ignore empty
            }
            const char *colon1 = strchr(spec, ':');
            const char *dash = strchr(spec, '-');
            if (colon1) {
                // min:pref:max
                long a = strtol(spec, NULL, 10);
                const char *p2 = colon1 + 1;
                const char *colon2 = strchr(p2, ':');
                if (!colon2) {
                    TVPrintError("Invalid -F spec: %s (expected min:pref:max)", spec);
                    exit(EXIT_FAILURE);
                }
                long b = strtol(p2, NULL, 10);
                long c = strtol(colon2 + 1, NULL, 10);
                minV = (int)a;
                prefV = (int)b;
                maxV = (int)c;
            } else if (dash) {
                // min-max (preferred defaults to max)
                long a = strtol(spec, NULL, 10);
                long b = strtol(dash + 1, NULL, 10);
                minV = (int)a;
                prefV = (int)b;
                maxV = (int)b;
            } else {
                // single fps
                long v = strtol(spec, NULL, 10);
                minV = (int)v;
                prefV = (int)v;
                maxV = (int)v;
            }
            // Normalize & validate: allow 0..240 (0 = unspecified)
            if (minV < 0)
                minV = 0;
            if (minV > 240)
                minV = 240;
            if (prefV < 0)
                prefV = 0;
            if (prefV > 240)
                prefV = 240;
            if (maxV < 0)
                maxV = 0;
            if (maxV > 240)
                maxV = 240;
            if (minV > 0 && maxV > 0 && minV > maxV) {
                int tmp = minV;
                minV = maxV;
                maxV = tmp;
            }
            if (prefV > 0) {
                if (minV > 0 && prefV < minV)
                    prefV = minV;
                if (maxV > 0 && prefV > maxV)
                    prefV = maxV;
            }
            gFpsMin = minV;
            gFpsPref = prefV;
            gFpsMax = maxV;
            TVLog(@"CLI: FPS preference set to min=%d pref=%d max=%d", gFpsMin, gFpsPref, gFpsMax);
            break;
        }
        case 'W': {
            double px = strtod(optarg, NULL);
            if (px == 0.0) {
                // 0 disables wheel emulation
                gWheelStepPx = 0.0;
                gWheelMaxStepPx = 0.0;
                TVLog(@"CLI: Wheel emulation disabled (-W 0)");
                break;
            }
            if (!(px > 4.0 && px <= 1000.0)) {
                TVPrintError("Invalid wheel step px: %s (expected 0 or >4..<=1000)", optarg);
                exit(EXIT_FAILURE);
            }
            gWheelStepPx = px;
            // Scale max step roughly 4x and adjust duration slope mildly
            gWheelMaxStepPx = fmax(2.0 * gWheelStepPx, 96.0) * 1.0;
            TVLog(@"CLI: Wheel step set to %.1f px (max=%.1f)", gWheelStepPx, gWheelMaxStepPx);
            break;
        }
        case 'w': {
            parseWheelOptions(optarg);
            break;
        }
        case 'N': {
            gWheelNaturalDir = YES;
            TVLog(@"CLI: Natural scroll direction enabled (-N)");
            break;
        }
        case 'M': {
            const char *val = optarg ? optarg : "std";
            if (strcmp(val, "std") == 0)
                gModMapScheme = 0;
            else if (strcmp(val, "altcmd") == 0)
                gModMapScheme = 1;
            else {
                TVPrintError("Invalid -M scheme: %s (expected std|altcmd)", val);
                exit(EXIT_FAILURE);
            }
            TVLog(@"CLI: Modifier mapping set to %s", gModMapScheme == 0 ? "std" : "altcmd");
            break;
        }
        case 'K': {
            gKeyEventLogging = YES;
            TVLog(@"CLI: Keyboard event logging enabled (-K)");
            break;
        }
        case 'E': {
            const char *val = optarg ? optarg : "off";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gAutoAssistEnabled = YES;
                TVLog(@"CLI: AssistiveTouch auto-activation enabled (-E %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gAutoAssistEnabled = NO;
                TVLog(@"CLI: AssistiveTouch auto-activation disabled (-E %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -E value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'U': {
            const char *val = optarg ? optarg : "off";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gCursorEnabled = YES;
                TVLog(@"CLI: Cursor enabled (-U %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gCursorEnabled = NO;
                TVLog(@"CLI: Cursor disabled (-U %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -U value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'O': {
            const char *val = optarg ? optarg : "off";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gOrientationSyncEnabled = YES;
                TVLog(@"CLI: Orientation observer enabled (-O %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gOrientationSyncEnabled = NO;
                TVLog(@"CLI: Orientation observer disabled (-O %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -O value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'o': {
            const char *val = optarg ? optarg : "0";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gOrientationFixQuad = 3; // legacy: "on" means 270° (original behavior)
                TVLog(@"CLI: Orientation fix quad=3 (-o %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gOrientationFixQuad = 0;
                TVLog(@"CLI: Orientation fix quad=0 (-o %s)", [@(val) UTF8String]);
            } else {
                long v = strtol(val, NULL, 10);
                if (v >= 0 && v <= 3) {
                    gOrientationFixQuad = (int)v;
                    TVLog(@"CLI: Orientation fix quad=%d (-o %s)", gOrientationFixQuad, [@(val) UTF8String]);
                } else {
                    TVPrintError("Invalid -o value: %s (expected 0..3 or on|off)", val);
                    exit(EXIT_FAILURE);
                }
            }
            break;
        }
        case 'I': {
            const char *val = optarg ? optarg : "off";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gUserClientNotifsEnabled = YES;
                TVLog(@"CLI: Client user notifications enabled (-I %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gUserClientNotifsEnabled = NO;
                TVLog(@"CLI: Client user notifications disabled (-I %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -I value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'i': {
            const char *val = optarg ? optarg : "off";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gUserSingleNotifsEnabled = YES;
                TVLog(@"CLI: Single user notifications enabled (-i %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gUserSingleNotifsEnabled = NO;
                TVLog(@"CLI: Single user notifications disabled (-i %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -i value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'H': {
            long hp = strtol(optarg ? optarg : "0", NULL, 10);
            if (hp < 0 || hp > 65535) {
                TVPrintError("Invalid HTTP port: %s (expected 0..65535)", optarg);
                exit(EXIT_FAILURE);
            }
            gHttpPort = (int)hp;
            TVLog(@"CLI: HTTP port set to %d (-H)", gHttpPort);
            break;
        }
        case 'D': {
            const char *path = optarg ? optarg : "";
            if (!path || path[0] != '/') {
                TVPrintError("Invalid httpDir path for -D: %s (must be absolute)", path);
                exit(EXIT_FAILURE);
            }
            gHttpDirOverride = strdup(path);
            TVLog(@"CLI: HTTP dir override set to %s (-D)", path);
            break;
        }
        case 'e': {
            const char *path = optarg ? optarg : "";
            if (!path || !*path) {
                TVPrintError("Invalid value for -e (sslcertfile)");
                exit(EXIT_FAILURE);
            }
            gSslCertPath = strdup(path);
            TVLog(@"CLI: SSL cert file set (-e %s)", path);
            break;
        }
        case 'k': {
            const char *path = optarg ? optarg : "";
            if (!path || !*path) {
                TVPrintError("Invalid value for -k (sslkeyfile)");
                exit(EXIT_FAILURE);
            }
            gSslKeyPath = strdup(path);
            TVLog(@"CLI: SSL key file set (-k %s)", path);
            break;
        }
        case 'B': {
            const char *val = optarg ? optarg : "on";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gBonjourEnabled = YES;
                TVLog(@"CLI: Bonjour advertisement enabled (-B %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gBonjourEnabled = NO;
                TVLog(@"CLI: Bonjour advertisement disabled (-B %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -B value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'T': {
            const char *val = optarg ? optarg : "off";
            if (strcasecmp(val, "on") == 0 || strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) {
                gFileTransferEnabled = YES;
                TVLog(@"CLI: TightVNC 1.x file transfer extension enabled (-T %s)", [@(val) UTF8String]);
            } else if (strcasecmp(val, "off") == 0 || strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0) {
                gFileTransferEnabled = NO;
                TVLog(@"CLI: TightVNC 1.x file transfer extension disabled (-T %s)", [@(val) UTF8String]);
            } else {
                TVPrintError("Invalid -T value: %s (expected on|off|1|0|true|false)", val);
                exit(EXIT_FAILURE);
            }
            break;
        }
        case 'V': {
            tvncVerboseLoggingEnabled = YES;
            TVLog(@"CLI: Verbose logging enabled (-V)");
            break;
        }
        case 'h':
        default: {
            printUsageAndExit(argv[0]);
            break;
        }
        }
    }

    // Reverse connection active -> override conflicting settings
    if (__reverseEnabled) {
        gPort = -1;    // disable listening port
        gHttpPort = 0; // disable HTTP server
        if (gHttpDirOverride) {
            free(gHttpDirOverride);
            gHttpDirOverride = NULL;
        }
        gBonjourEnabled = NO; // disable Bonjour when reverse is used
        TVLog(@"CLI: Reverse enabled -> port=-1, http=0, bonjour=off");
    }
}

#pragma mark - Display

static rfbScreenInfoPtr gScreen = NULL;
static void (^gFrameHandler)(CMSampleBufferRef) = nil;

static int gWidth = 0;
static int gHeight = 0;
static int gSrcWidth = 0;      // capture source width
static int gSrcHeight = 0;     // capture source height
static size_t gFBSize = 0;     // in bytes
static int gBytesPerPixel = 4; // ARGB/BGRA 32-bit

#if defined(TV106_RFB_H264)
#import "TV114Publish.h"
#import "TV115Window.h"
#include "TV136Handoff.h"
#include "TV138Capture.h"
#include "TV139Study.h"
#include "TV140Idle.h"
static thread_local tv139::Lines g139Reports{};
static thread_local tv139::Sample g139Row{};
static tv139::History g139History;
static void tv139Unlocked(rfbClientPtr cl,uint64_t start,uint64_t end);

#include "TV137Trace.h"
static tv136::Window g136Window;
#import "TVLAN.h"
#import "TV119Source.h"
#import "TV122Geometry.h"
#import "TV122Metal.h"
// Main owns the back slot except for a scoped swap while rendering. Keep a short
// lock for copying a reference across rfbNewFramebuffer and client changes.
// These slots never own the LibVNCServer framebuffer allocation.
// Tag the exact front image, not the most recently captured tick. A
// coalesced back buffer is never allowed to change an in-flight stamp.
struct TV129Stamp {
    uint64_t source, ready, published;
    const void *address;
    tv137::Counters counters;
};
static TV129Stamp gStampBack, gStampFront;
static TV129Wake gPublishWake;
static std::atomic<uint64_t> gTicks{0}, gLateTicks{0}, gWakePublished{0};
#ifndef TV142_SHADOW
#define TV142_SHADOW 0
#endif
#if TV142_SHADOW
#include "TV142Shadow.h"
static tv142::Slot g142Discard;
static tv142::Ticks g142Ticks;
static thread_local tv142::Sent g142Current{},g142Previous{};
#endif
static uint64_t gTickStart; // capture thread only
void tv139DisplayChanged(void) {
    if (gTickStart) g139History.changed(gTickStart);
#if TV142_SHADOW
    if (gTickStart) g142Ticks.changed(gTickStart,clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
#endif
}
static CVPixelBufferRef gMetalBack, gMetalFront;
static const void *gMetalAddress;
static pthread_mutex_t gMetalMutex = PTHREAD_MUTEX_INITIALIZER;
static std::atomic<uint64_t> gMetalFrames{0}, gSmallRotations{0}, gMetalEncoded{0};
static void tv122DiscardBack(void) {
    if (gMetalBack) CVPixelBufferRelease(gMetalBack);
    gMetalBack = NULL;
}
// The caller holds gMetalMutex and releases the returned reference outside.
static CVPixelBufferRef tv122ExchangeLocked(const void *address,uint64_t published) {
    CVPixelBufferRef old = gMetalFront;
    gMetalFront = gMetalBack;
    gMetalBack = NULL;
    gMetalAddress = gMetalFront ? address : NULL;
    gStampFront = address ? gStampBack : TV129Stamp{};
    if (address) {
        gStampFront.published = published;
        gStampFront.address = address;
    }
    return old;
}
static void tv122Exchange(const void *address) {
    pthread_mutex_lock(&gMetalMutex);
    CVPixelBufferRef old=tv122ExchangeLocked(address,clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
    pthread_mutex_unlock(&gMetalMutex);
    if (old) CVPixelBufferRelease(old);
}
static CVPixelBufferRef tv122CopyFront(const void *address, int w, int h) {
    CVPixelBufferRef result = NULL;
    pthread_mutex_lock(&gMetalMutex);
    if (gMetalFront && gMetalAddress == address &&
        CVPixelBufferGetWidth(gMetalFront) == (size_t)w && CVPixelBufferGetHeight(gMetalFront) == (size_t)h)
        result = CVPixelBufferRetain(gMetalFront);
    pthread_mutex_unlock(&gMetalMutex);
    return result;
}
static TV129Stamp tv129Front(const void *address) {
    pthread_mutex_lock(&gMetalMutex);
    const TV129Stamp stamp = address && address == gStampFront.address ? gStampFront : TV129Stamp{};
    pthread_mutex_unlock(&gMetalMutex);
    return stamp;
}
#include "TV135Probe.h"
static tv135::Release g135Release;
static thread_local tv135::Span g135Span{};
static thread_local tv137::Row g137Row{};
static void tv137Released(rfbClientPtr cl,uint64_t heldNs);
static thread_local tv135::Batch g135Batch{};
static int g135BackRotation = -1; // Main writes, constant during a render
static TV114Publish gPublish;
static std::atomic<uint64_t> gViewerEpoch{0};
static std::atomic<uint64_t> gNativeBlockedEpoch{UINT64_MAX};
#endif
static void *gFrontBuffer = NULL; // Exposed to VNC clients via gScreen->frameBuffer
static void *gBackBuffer = NULL;  // We render into this and then swap

static void tvLabAllocate(void **a,void **b,int w,int h,size_t bytes) {
#if defined(TV106_RFB_H264)
    if (gScale==1.0 && gBytesPerPixel==4 && gNativeMode!=TV123Classic &&
        w==2208 && h==1242) {
        if (tvLabFramePair(a,b,w,h,bytes)) return;
        TVLog(@"V10.43 RFB50 phase=mirrorPlan blit=0 shared=0 size=%dx%d",w,h);
    }
#else
    (void)w; (void)h;
#endif
    *a=calloc(1,bytes);
    *b=calloc(1,bytes);
}
static void tvLabRelease(void *memory) {
#if defined(TV106_RFB_H264)
    tvLabFreeFrame(memory);
#else
    free(memory);
#endif
}

static int setDesktopSizeHook(int width, int height, int numScreens, rfbExtDesktopScreen *extDesktopScreens,
                              rfbClientPtr cl) {
    (void)cl;
    (void)numScreens;
    (void)extDesktopScreens;
    [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
    // We do not support client-initiated resizing
    return rfbExtDesktopSize_ResizeProhibited;
}

#pragma mark - Frame Handlers

// Skip vImage scaling when src/dst size difference is small; copy with pad/crop instead.
static const int cNoScalePadThresholdPx = 8;

static std::atomic<int> gRotationQuad(0); // 0=0°, 1=90°, 2=180°, 3=270° (clockwise)
static void *gRotateScratch = NULL;       // rotation scratch (for 90°/270°)
static size_t gRotateScratchSize = 0;     // bytes
static void *gScaleTemp = NULL;           // vImage scale temp buffer
static size_t gScaleTempSize = 0;         // bytes

// Align width up to a multiple of 4 (helps encoders/clients). Preserve aspect by adjusting height.
NS_INLINE void alignDimensions(int rawW, int rawH, int *alignedW, int *alignedH) {
    if (rawW <= 0)
        rawW = 1;
    if (rawH <= 0)
        rawH = 1;
    // Round width up to next multiple of 4
    int w4 = (rawW + 3) & ~3;
    long long numer = (long long)rawH * (long long)w4;
    int hAdj = (int)((numer + rawW / 2) / rawW); // rounded to nearest
    if (hAdj <= 0)
        hAdj = 1;
    *alignedW = w4;
    *alignedH = hAdj;
}

// Resize framebuffer according to rotation (0/180 keep WxH from src, 90/270 swap), then apply scale
NS_INLINE void maybeResizeFramebufferForRotation(int rotQ) {
    // Source capture size (portrait-orientated)
    int srcW = gSrcWidth;
    int srcH = gSrcHeight;
    if (srcW <= 0 || srcH <= 0)
        return;

    // Rotate at source dimension stage
    int rotW = (rotQ % 2 == 0) ? srcW : srcH;
    int rotH = (rotQ % 2 == 0) ? srcH : srcW;

    // Apply output scaling then align width to multiple of 4 (adjust height to preserve aspect)
    int outWraw = (gScale > 0.0 && gScale < 1.0) ? MAX(1, (int)floor((double)rotW * gScale)) : rotW;
    int outHraw = (gScale > 0.0 && gScale < 1.0) ? MAX(1, (int)floor((double)rotH * gScale)) : rotH;
    int outW = 0, outH = 0;
    alignDimensions(outWraw, outHraw, &outW, &outH);

    if (outW == gWidth && outH == gHeight)
        return; // no change

#if defined(TV106_RFB_H264)
    gPublishWake.cancel();
    gPublish.complete(); // Never retry a previous orientation.
    tv122DiscardBack();
    tv122Exchange(NULL);
#endif
    // Allocate new double buffers
    size_t newFBSize = (size_t)outW * (size_t)outH * (size_t)gBytesPerPixel;
    void *newFront=nullptr, *newBack=nullptr;
    tvLabAllocate(&newFront,&newBack,outW,outH,newFBSize);
    if (!newFront || !newBack) {
        TVPrintError("Failed to allocate required frame buffers");
        exit(EXIT_FAILURE);
    }

    // Swap buffers into screen & notify clients
    gWidth = outW;
    gHeight = outH;
    gFBSize = newFBSize;

    if (gScreen) {
        // Update server with new framebuffer
        rfbNewFramebuffer(gScreen, (char *)newFront, gWidth, gHeight, 8, 3, gBytesPerPixel);
        // Restore BGRA little-endian channel layout (R shift=16, G=8, B=0)
        int bps = 8;
        gScreen->serverFormat.redShift = bps * 2;   // 16
        gScreen->serverFormat.greenShift = bps * 1; // 8
        gScreen->serverFormat.blueShift = 0;        // 0
        gScreen->paddedWidthInBytes = gWidth * gBytesPerPixel;
    }

    // Free old buffers and store new pointers
    if (gFrontBuffer)
        tvLabRelease(gFrontBuffer);
    if (gBackBuffer)
        tvLabRelease(gBackBuffer);
    gFrontBuffer = newFront;
    gBackBuffer = newBack;

    // Keep gScreen->frameBuffer in sync (rfbNewFramebuffer already did, but ensure local)
    if (gScreen)
        gScreen->frameBuffer = (char *)gFrontBuffer;

    TVLog(@"Resize: framebuffer changed to %dx%d (rotQ=%d, scale=%.3f)", gWidth, gHeight, rotQ, gScale);
}

// Ensure scratch buffer for rotation is available and large enough
NS_INLINE int ensureRotateScratch(size_t w, size_t h) {
    size_t need = w * h * (size_t)gBytesPerPixel;
    if (need == 0)
        return -1;
    if (gRotateScratchSize >= need && gRotateScratch)
        return 0;
    void *nbuf = realloc(gRotateScratch, need);
    if (!nbuf)
        return -1;
    memset(nbuf, 0, need);
    gRotateScratch = nbuf;
    gRotateScratchSize = need;
    return 0;
}

NS_INLINE int ensureScaleTemp(size_t srcW, size_t srcH, size_t dstW, size_t dstH, vImage_Flags flags) {
    vImage_Buffer s = {.data = NULL,
                       .height = (vImagePixelCount)srcH,
                       .width = (vImagePixelCount)srcW,
                       .rowBytes = srcW * (size_t)gBytesPerPixel};
    vImage_Buffer d = {.data = NULL,
                       .height = (vImagePixelCount)dstH,
                       .width = (vImagePixelCount)dstW,
                       .rowBytes = dstW * (size_t)gBytesPerPixel};
    vImage_Error need = vImageScale_ARGB8888(&s, &d, NULL, flags | kvImageGetTempBufferSize);
    if (need < 0)
        return -1;
    size_t nbytes = (size_t)need;
    if (nbytes == 0)
        return 0;
    if (gScaleTempSize >= nbytes && gScaleTemp)
        return 0;
    void *nbuf = realloc(gScaleTemp, nbytes);
    if (!nbuf)
        return -1;
    memset(nbuf, 0, nbytes);
    gScaleTemp = nbuf;
    gScaleTempSize = nbytes;
    return 0;
}

// Row-by-row copy to convert a possibly-strided captured buffer into a tightly packed VNC buffer.
NS_INLINE void copyWithStrideTight(uint8_t *dstTight, const uint8_t *src, int width, int height,
                                   size_t srcBytesPerRow) {
    size_t dstBPR = (size_t)width * gBytesPerPixel;
    for (int y = 0; y < height; ++y) {
        memcpy(dstTight + (size_t)y * dstBPR, src + (size_t)y * srcBytesPerRow, dstBPR);
    }
}

// Copy with small pad/crop to avoid expensive scaling when sizes are close.
// Strategy:
// - Copy overlap region at (0,0) with width=min(srcW,dstW), height=min(srcH,dstH)
// - If dst wider, horizontally replicate the last pixel in each row to fill the right pad.
// - If dst taller, vertically replicate the last valid row to fill the bottom pad.
NS_INLINE void copyPadOrCropToTight(uint8_t *dstTight, int dstW, int dstH, const uint8_t *src, int srcW, int srcH,
                                    size_t srcBytesPerRow) {
    const int bpp = gBytesPerPixel;
    const size_t dstBPR = (size_t)dstW * (size_t)bpp;
    const int overlapW = srcW < dstW ? srcW : dstW;
    const int overlapH = srcH < dstH ? srcH : dstH;

    // 1) Copy overlap region row-by-row
    if (overlapW > 0 && overlapH > 0) {
        const size_t copyBytes = (size_t)overlapW * (size_t)bpp;
        for (int y = 0; y < overlapH; ++y) {
            uint8_t *drow = dstTight + (size_t)y * dstBPR;
            const uint8_t *srow = src + (size_t)y * srcBytesPerRow;
            memcpy(drow, srow, copyBytes);
            // 2) Right pad by replicating last pixel if needed
            if (dstW > overlapW) {
                const uint8_t *lastPx = (overlapW > 0) ? (drow + ((size_t)overlapW - 1) * (size_t)bpp) : drow;
                for (int x = overlapW; x < dstW; ++x) {
                    memcpy(drow + (size_t)x * (size_t)bpp, lastPx, (size_t)bpp);
                }
            }
        }
    }

    // 3) Bottom pad by replicating last valid row if needed
    if (dstH > overlapH) {
        uint8_t *lastRow = (overlapH > 0) ? (dstTight + (size_t)(overlapH - 1) * dstBPR) : dstTight;
        for (int y = overlapH; y < dstH; ++y) {
            uint8_t *drow = dstTight + (size_t)y * dstBPR;
            memcpy(drow, lastRow, dstBPR);
        }
    }
}

NS_INLINE void swapBuffers(void) {
    void *tmp = gFrontBuffer;
    gFrontBuffer = gBackBuffer;
    gBackBuffer = tmp;
#if defined(TV106_RFB_H264)
    tv122Exchange(gFrontBuffer);
#endif
    gScreen->frameBuffer = (char *)gFrontBuffer;
}

// Blocking lock helpers (original behavior): lock all clients, then unlock all.
NS_INLINE void lockAllClientsBlocking(void) {
    rfbClientIteratorPtr it = rfbGetClientIterator(gScreen);
    rfbClientPtr cl;
    while ((cl = rfbClientIteratorNext(it))) {
        pthread_mutex_lock(&cl->sendMutex);
    }
    rfbReleaseClientIterator(it);
}

NS_INLINE void unlockAllClientsBlocking(void) {
    rfbClientIteratorPtr it = rfbGetClientIterator(gScreen);
    rfbClientPtr cl;
    while ((cl = rfbClientIteratorNext(it))) {
        pthread_mutex_unlock(&cl->sendMutex);
    }
    rfbReleaseClientIterator(it);
}

#if defined(TV106_RFB_H264)
static std::atomic<uint64_t> gCapturedFrames{0};
static std::atomic<uint64_t> gSourceNs{0}, gScaleNs{0}, gFastFrames{0}, gBoxFrames{0};
static std::atomic<uint64_t> gRenderNs{0}, gTransferNs{0}, gWrapNs{0}, gUnchangedFrames{0};
// The shared framebuffer must retain its quality for mixed and legacy viewers.
static std::atomic<int> gAttachedViewers{0}, gH264Viewers{0};
static std::atomic<uint64_t> gCaptureWorkNs{0}, gPublishWaitNs{0};
static std::atomic<uint64_t> gPublished{0}, gDelayed{0}, gReplaced{0};

// This fast path only applies to one low-delay H.264 viewer. No sender lock
// is ever released during an encode/write. Capture keeps its own back buffer.
static bool tv114SingleViewer(void) {
    return gH264LowDelay && gFpsPref >= 60 && gAttachedViewers.load() == 1 && gH264Viewers.load() == 1;
}

static bool tv122HalfViewer(int q) {
    return gH264MetalHalf && gH264FastScale && gBytesPerPixel == 4 && tv114SingleViewer() &&
           tv122HalfLayout(gSrcWidth,gSrcHeight,gWidth,gHeight,q);
}

static bool tv123FullViewer(int q) {
    return gNativeMode != TV123Classic && gScale == 1.0 && gBytesPerPixel == 4 &&
           tv114SingleViewer() && gNativeBlockedEpoch.load() != gViewerEpoch.load() &&
           tv123Layout(gSrcWidth,gSrcHeight,gWidth,gHeight,q);
}

bool tv122DirectCapture(void) {
    const int q = gOrientationSyncEnabled ? gRotationQuad.load(std::memory_order_relaxed)&3 : 0;
    return tv122MetalReady() && (tv122HalfViewer(q) || tv123FullViewer(q));
}

static bool tv122RotateSmall(vImage_Buffer src, int q) {
    const size_t w=(size_t)gWidth, h=(size_t)gHeight;
    if (!q || ensureRotateScratch(w,h) != 0 ||
        !tv122PreScale(src.data,src.width,src.height,src.rowBytes,gRotateScratch,gRotateScratchSize,w,h,q))
        return false;
    const size_t uw = q & 1 ? h : w, uh = q & 1 ? w : h;
    vImage_Buffer upright = { gRotateScratch, uh, uw, uw*4 };
    vImage_Buffer dst = { gBackBuffer, h, w, w*4 };
    const uint8_t turn = q == 1 ? kRotate90DegreesClockwise :
        q == 2 ? kRotate180DegreesClockwise : kRotate270DegreesClockwise;
    uint8_t bg[4] = {};
    return vImageRotate90_ARGB8888(&upright,&dst,turn,bg,kvImageNoFlags)==kvImageNoError;
}

static void tv122CheckFeedback(rfbClientPtr cl);
static void tv114TryPublish(void) {
    if (!gScreen || !gPublish.valid(gViewerEpoch.load()) || !tv114SingleViewer()) {
        gPublishWake.cancel();
        gPublish.complete();
        if (gScreen && gAttachedViewers.load() > 0) [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
        return;
    }
    // Keep the iterator's reference until the exact client we locked is unlocked.
    rfbClientIteratorPtr it = rfbGetClientIterator(gScreen);
    rfbClientPtr cl = it ? rfbClientIteratorNext(it) : nullptr;
    // LibVNCServer can link a handshake client before its new-client hook.
    // Never publish while holding a lock belonging to the wrong viewer.
    if (!cl || cl->next || !gPublish.valid(gViewerEpoch.load())) {
        if (it) rfbReleaseClientIterator(it);
        gPublish.complete();
        [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
        return;
    }
    if (pthread_mutex_trylock(&cl->sendMutex) == 0) {
        gPublishWake.cancel();
        if (gPublish.valid(gViewerEpoch.load()) && tv114SingleViewer()) {
            swapBuffers();
            tv122CheckFeedback(cl);
            gPublished.fetch_add(1, std::memory_order_relaxed);
            rfbMarkRectAsModified(gScreen, 0, 0, gWidth, gHeight);
        } else {
            [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
        }
        pthread_mutex_unlock(&cl->sendMutex);
        rfbReleaseClientIterator(it);
        gPublish.complete();
        return;
    }
    rfbReleaseClientIterator(it);
    // No pixels, client pointer or sample buffer escape to the retry block.
    // One pending wakeup also drains the last change on an idle screen.
    gPublishWake.request();
    const unsigned delayMs = gPublish.retry();
    if (!delayMs) return;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delayMs * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{
        gPublish.timer = false;
        if (gPublish.pending) tv114TryPublish();
    });
}

// LibVNCServer calls this after releasing sendMutex. The existing timer
// covers a missed race, disconnection and senders without the new hook.
static void tv135WakeAsBefore(void) {
    if (!gPublishWake.take()) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        gPublishWake.arrived();
        if (!gPublish.pending) return;
        const uint64_t prior = gPublished.load(std::memory_order_relaxed);
        tv114TryPublish();
        if (gPublished.load(std::memory_order_relaxed) != prior)
            gWakePublished.fetch_add(1,std::memory_order_relaxed);
    });
}

#include "TV138Capture.inc"
static bool tv136TryHandoff(rfbClientPtr cl,uint64_t epoch,uint64_t released);
extern "C" void tv136SenderReady(rfbClientPtr cl) {
    // Called on the same writer immediately after UNLOCK. Never retain cl.
    const auto end=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const uint64_t generation=gViewerEpoch.load();
    const auto span=g135Span;
    g135Span={};
    const bool valid=span.valid && span.epoch==generation;
    if (valid) g135Release.note(end);
    if (!valid || !tv136TryHandoff(cl,generation,end)) tv135WakeAsBefore();
    // The send mutex is released and the wake or handoff has already run.
    tv139Unlocked(cl,span.start,end);
#if TV142_SHADOW
    if (valid) g142Current.release=end;
    else g142Current={};
#endif
    if (g137Row.frame && span.start && end>=span.start)
        tv137Released(cl,end-span.start);
    g137Row.frame=0;
    if (g135Batch.add(span,generation,end)) {
        const auto b=g135Batch;
        g135Batch={};
        const double k=b.count*1000000.0;
        TVLog(@"V10.43 RFB50 phase=service135 epoch=%llu n=%u holdMs=%.3f maxHoldMs=%.3f over=%u submitMs=%.3f finishMs=%.3f drains=%u writeMs=%.3f",
              (unsigned long long)b.epoch,b.count,b.held/k,b.maximum/1e6,b.over,
              b.submit/k,b.finish/k,b.drains,b.write/k);
    }
}

// Main queue only. Sample a pending frame immediately before invalidation.
// This is a counterfactual, not authorization to publish from another thread.
static void tv135Shadow(uint64_t epoch,int rotation) {
    static uint64_t generation=0,first=0;
    static unsigned n=0;
    static tv135::Shadow fast,slow;
    static unsigned before19=0,after19=0,noMark19=0;
    const auto now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!n || epoch!=generation || now<first || now-first>4000*tv135::ms ||
        gWidth!=2208 || gHeight!=1242 || rotation!=g135BackRotation) {
        generation=epoch; first=now; n=0; fast={}; slow={};
        before19=after19=noMark19=0;
    }
    if (gWidth!=2208 || gHeight!=1242 || gNativeMode!=TV123Apple ||
        !tv123FullViewer(rotation) || !tv122MetalReady()) {
        n=0;
        return;
    }
    if (gPublish.pending) {
        const bool valid=gPublish.valid(epoch) && gViewerEpoch.load()==epoch &&
                         rotation==g135BackRotation && gMetalBack!=NULL;
        const uint64_t released=g135Release.last.load(std::memory_order_relaxed);
        // The sampled release is a clue, not proof that all gates passed.
        if (valid && gStampBack.source && gStampBack.source<=gStampBack.ready &&
            gStampBack.ready<=gTickStart && gTickStart<=released && released<=now &&
            released-gStampBack.source<=tv136::ageLimitNs) {
            if (!g138RenderBoundary) ++noMark19;
            else if (released<g138RenderBoundary) ++before19;
            else ++after19;
        }
        fast.observe(gStampBack.source,gStampBack.ready,gTickStart,now,released,80000,valid);
        slow.observe(gStampBack.source,gStampBack.ready,gTickStart,now,released,350000,valid);
    }
    if (++n==120) {
        TVLog(@"V10.43 RFB50 phase=shadow135 epoch=%llu n=%u replaced=%u invalid=%u inside=%u fast18=%u fast19=%u fast20=%u slow18=%u slow19=%u slow20=%u before19=%u after19=%u noMark19=%u",
              (unsigned long long)generation,n,fast.replaced,fast.invalid,fast.inside,
              fast.le18,fast.le19,fast.le20,slow.le18,slow.le19,slow.le20,before19,after19,noMark19);
        n=0;
    }
}

void tv129CaptureTick(void) {
    g138RenderBoundary=0;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    gTicks.fetch_add(1,std::memory_order_relaxed);
    if (gTickStart && now > gTickStart + 25000000ULL)
        gLateTicks.fetch_add(1,std::memory_order_relaxed);
    // Give a recent image one nonblocking chance before starting the next
    // expensive render, even if the timer has not been serviced yet.
    if (gPublish.pending && gStampBack.ready && now >= gStampBack.ready &&
        now - gStampBack.ready < 16666667ULL && gPublish.valid(gViewerEpoch.load()))
        tv114TryPublish();
    gTickStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#if TV142_SHADOW
    g142Ticks.tick(gTickStart);
#endif
}

#endif

static void handleFramebuffer(CMSampleBufferRef sampleBuffer) {
#if defined(TV106_RFB_H264)
    const uint64_t epoch = gViewerEpoch.load();
    const uint64_t captureStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#endif

#if DEBUG
    // Perf: overall start timestamp
    CFAbsoluteTime __tv_tStart = CFAbsoluteTimeGetCurrent();
#endif

    CVPixelBufferRef pb = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!pb) {
        TVLogVerbose(@"sampleBuffer has no image buffer (skip)");
        return;
    }

    const size_t width = CVPixelBufferGetWidth(pb), height = CVPixelBufferGetHeight(pb);
    // Determine rotation and resize framebuffer if orientation implies new dimensions.
    int rotQ = (gOrientationSyncEnabled ? gRotationQuad.load(std::memory_order_relaxed) : 0) & 3;

#if DEBUG
    CFAbsoluteTime __tv_tResize0 = CFAbsoluteTimeGetCurrent();
#endif

    maybeResizeFramebufferForRotation(rotQ);

#if DEBUG
    CFAbsoluteTime __tv_tResize1 = CFAbsoluteTimeGetCurrent();
    CFTimeInterval __tv_msResize = (__tv_tResize1 - __tv_tResize0) * 1000.0;
    TVLogVerbose(@"maybeResize(rotQ=%d) took %.3f ms (server=%dx%d, src=%zux%zu)", rotQ, __tv_msResize, gWidth, gHeight,
                 width, height);
#endif

    if ((int)width != gWidth || (int)height != gHeight) {
        // With scaling enabled, this is expected; log once for info. Without scaling, warn once.
        static BOOL sLoggedSizeInfoOnce = NO;
        if (!sLoggedSizeInfoOnce) {
            sLoggedSizeInfoOnce = YES;
            if (gScale != 1.0) {
                TVLogVerbose(@"Scaling source %zux%zu -> output %dx%d (scale=%.3f)", width, height, gWidth, gHeight,
                             gScale);
            } else {
                TVLogVerbose(@"Captured frame size %zux%zu differs from server %dx%d; cropping/copying minimum region.",
                             width, height, gWidth, gHeight);
            }
        }
    }

    // Copy/Rotate/Scale into back buffer. ScreenCapturer is always portrait-oriented.
    // Resolve the output image before CPU locking. Metal reads the capture
    // surface and writes the final orientation in one compute pass.
    bool prepared = false;
#if defined(TV106_RFB_H264)
    tv135Shadow(epoch,rotQ);
#if TV142_SHADOW
    if (gPublish.invalidate()) {
        const auto discarded=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        const auto count=gReplaced.fetch_add(1,std::memory_order_relaxed)+1;
        if (gPublish.epoch==epoch && gViewerEpoch.load()==epoch &&
            gWidth==2208 && gHeight==1242 && rotQ==g135BackRotation &&
            gNativeMode==TV123Apple && gMetalBack && tv123FullViewer(rotQ) &&
            gStampBack.counters.replaced==count-1)
            g142Discard.put({epoch,count,gStampBack.source,gStampBack.ready,gTickStart,discarded,rotQ});
    }
#else
    if (gPublish.invalidate()) gReplaced.fetch_add(1, std::memory_order_relaxed);
#endif
    tv122DiscardBack();
    const uint64_t fastStartNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const bool half = width == (size_t)gSrcWidth && height == (size_t)gSrcHeight && tv122HalfViewer(rotQ);
    const bool full = width == (size_t)gSrcWidth && height == (size_t)gSrcHeight && tv123FullViewer(rotQ);
    if (half || full) {
        gMetalBack = tv122MetalFrame(pb,rotQ,gWidth,gHeight,gBackBuffer,full);
        prepared = gMetalBack != NULL;
        if (prepared) gMetalFrames.fetch_add(1,std::memory_order_relaxed);
        else if (full && tv123MetalDisabled()) gNativeBlockedEpoch.store(epoch);
    }
#endif
    const bool cpuRead = !prepared;
    if (cpuRead && CVPixelBufferLockBaseAddress(pb,kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
        return;
    }
    uint8_t *base = cpuRead ? (uint8_t *)CVPixelBufferGetBaseAddress(pb) : NULL;
    const size_t srcBPR = CVPixelBufferGetBytesPerRow(pb);
    if (cpuRead && (!base || srcBPR < width * 4)) {
        CVPixelBufferUnlockBaseAddress(pb,kCVPixelBufferLock_ReadOnly);
        [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
        return;
    }
    bool needsRotate = (rotQ != 0);

    vImage_Buffer srcBuf = {
        .data = base, .height = (vImagePixelCount)height, .width = (vImagePixelCount)width, .rowBytes = srcBPR};

    vImage_Buffer stage = srcBuf; // after rotation
    vImage_Buffer rotBuf = {0};

#if DEBUG
    CFTimeInterval __tv_msRotate = 0.0;
    CFTimeInterval __tv_msScaleOrCopy = 0.0;
#endif

#if defined(TV106_RFB_H264)
    if (!prepared && half && needsRotate && tv122RotateSmall(srcBuf,rotQ)) {
        prepared = true;
        gSmallRotations.fetch_add(1,std::memory_order_relaxed);
    }
    if (prepared && half) gBoxFrames.fetch_add(1,std::memory_order_relaxed);
#endif
    if (!prepared && needsRotate) {

#if DEBUG
        CFAbsoluteTime __tv_tRot0 = CFAbsoluteTimeGetCurrent();
#endif

        size_t rotW = (rotQ % 2 == 0) ? (size_t)width : (size_t)height;
        size_t rotH = (rotQ % 2 == 0) ? (size_t)height : (size_t)width;
        if (ensureRotateScratch(rotW, rotH) != 0) {
            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            return;
        }

        rotBuf.data = gRotateScratch;
        rotBuf.width = (vImagePixelCount)rotW;
        rotBuf.height = (vImagePixelCount)rotH;
        rotBuf.rowBytes = rotW * (size_t)gBytesPerPixel;

        uint8_t rotConst = kRotate0DegreesClockwise;
        switch (rotQ) {
        case 1:
            rotConst = kRotate90DegreesClockwise;
            break;
        case 2:
            rotConst = kRotate180DegreesClockwise;
            break;
        case 3:
            rotConst = kRotate270DegreesClockwise;
            break;
        default:
            rotConst = kRotate0DegreesClockwise;
            break;
        }

        uint8_t bg[4] = {0, 0, 0, 0};
        vImage_Error rerr = vImageRotate90_ARGB8888(&srcBuf, &rotBuf, rotConst, bg, kvImageNoFlags);
        if (rerr != kvImageNoError) {
            static BOOL sLoggedRotErrOnce = NO;
            if (!sLoggedRotErrOnce) {
                sLoggedRotErrOnce = YES;
                TVLog(@"vImageRotate90_ARGB8888 failed: %ld", (long)rerr);
            }

            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            return;
        }

        stage = rotBuf;

#if DEBUG
        CFAbsoluteTime __tv_tRot1 = CFAbsoluteTimeGetCurrent();
        __tv_msRotate = (__tv_tRot1 - __tv_tRot0) * 1000.0;
        TVLogVerbose(@"rotate %d*90 took %.3f ms (rotW=%zu, rotH=%zu)", rotQ, __tv_msRotate, (size_t)rotBuf.width,
                     (size_t)rotBuf.height);
#endif
    }

#if defined(TV106_RFB_H264)
    const uint64_t scaleStartNs = prepared ? fastStartNs : clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    bool usedFastScale = prepared && half;
#endif
    // Scale stage to back buffer (tightly packed)
    vImage_Buffer dstBuf = {.data = gBackBuffer,
                            .height = (vImagePixelCount)gHeight,
                            .width = (vImagePixelCount)gWidth,
                            .rowBytes = (size_t)gWidth * (size_t)gBytesPerPixel};
    if (prepared) {
        // Metal or the small CPU rotation already filled the tight buffer.
    } else if (stage.width == dstBuf.width && stage.height == dstBuf.height && gScale == 1.0) {

#if DEBUG
        CFAbsoluteTime __tv_tCopy0 = CFAbsoluteTimeGetCurrent();
#endif

        copyWithStrideTight((uint8_t *)dstBuf.data, (const uint8_t *)stage.data, gWidth, gHeight, stage.rowBytes);

#if DEBUG
        CFAbsoluteTime __tv_tCopy1 = CFAbsoluteTimeGetCurrent();
        __tv_msScaleOrCopy = (__tv_tCopy1 - __tv_tCopy0) * 1000.0;
        TVLogVerbose(@"copy stage->back (tight) took %.3f ms", __tv_msScaleOrCopy);
#endif

    } else {

        // Small-diff pad/crop fast path to avoid vImageScale when sizes are close
        int dW = (int)dstBuf.width - (int)stage.width;
        int dH = (int)dstBuf.height - (int)stage.height;
        if (cNoScalePadThresholdPx > 0 && dW <= cNoScalePadThresholdPx && dW >= -cNoScalePadThresholdPx &&
            dH <= cNoScalePadThresholdPx && dH >= -cNoScalePadThresholdPx) {

#if DEBUG
            CFAbsoluteTime __tv_tPad0 = CFAbsoluteTimeGetCurrent();
#endif

            copyPadOrCropToTight((uint8_t *)dstBuf.data, (int)dstBuf.width, (int)dstBuf.height,
                                 (const uint8_t *)stage.data, (int)stage.width, (int)stage.height, stage.rowBytes);

#if DEBUG
            CFAbsoluteTime __tv_tPad1 = CFAbsoluteTimeGetCurrent();
            __tv_msScaleOrCopy = (__tv_tPad1 - __tv_tPad0) * 1000.0;
            TVLogVerbose(@"pad/crop copy stage->back took %.3f ms (stage=%zux%zu -> dst=%dx%d, thr=%d)",
                         __tv_msScaleOrCopy, (size_t)stage.width, (size_t)stage.height, gWidth, gHeight,
                         cNoScalePadThresholdPx);
#endif

        } else {

#if DEBUG
            CFAbsoluteTime __tv_tScale0 = CFAbsoluteTimeGetCurrent();
#endif

            bool scaled = false;
            vImage_Flags scaleFlags = kvImageHighQualityResampling;
#if defined(TV106_RFB_H264)
            const int viewers = gAttachedViewers.load();
            if (gH264FastScale && gFpsPref >= 60 && viewers > 0 && gH264Viewers.load() == viewers &&
                dstBuf.width < stage.width && dstBuf.height < stage.height) {
                scaleFlags = kvImageNoFlags; // vImage default Lanczos-3, same output geometry
                usedFastScale = true;
                if (tv114SingleViewer() && gBytesPerPixel == 4) {
                    scaled = tv116HalfBGRA(stage.data, stage.width, stage.height, stage.rowBytes,
                                           dstBuf.data, dstBuf.width, dstBuf.height, dstBuf.rowBytes);
                    if (scaled) gBoxFrames.fetch_add(1, std::memory_order_relaxed);
                }
            }
#endif
            if (!scaled) {
                if (ensureScaleTemp(stage.width, stage.height, dstBuf.width, dstBuf.height, scaleFlags) != 0) {
                    [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
                    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                    return;
                }

                vImage_Error err = vImageScale_ARGB8888(&stage, &dstBuf, gScaleTemp, scaleFlags);
                if (err != kvImageNoError) {
                    [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
                    static BOOL sLoggedVImageErrOnce = NO;
                    if (!sLoggedVImageErrOnce) {
                        sLoggedVImageErrOnce = YES;
                        TVLog(@"vImageScale_ARGB8888 failed: %ld", (long)err);
                    }
                    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                    return;
                }
            }

#if DEBUG
            CFAbsoluteTime __tv_tScale1 = CFAbsoluteTimeGetCurrent();
            __tv_msScaleOrCopy = (__tv_tScale1 - __tv_tScale0) * 1000.0;
            TVLogVerbose(@"scale stage->back took %.3f ms (stage=%zux%zu -> dst=%dx%d)", __tv_msScaleOrCopy,
                         (size_t)stage.width, (size_t)stage.height, gWidth, gHeight);
#endif
        }
    }

#if defined(TV106_RFB_H264)
    const uint64_t scaleNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - scaleStartNs;
    ScreenCapturer *capturer = [ScreenCapturer sharedCapturer];
    const uint64_t sourceNs = capturer.lastSourceNs;
#endif
#if DEBUG
    CFAbsoluteTime __tv_tUnlock0 = CFAbsoluteTimeGetCurrent();
#endif

    if (cpuRead) CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);

#if DEBUG
    CFAbsoluteTime __tv_tUnlock1 = CFAbsoluteTimeGetCurrent();
    CFTimeInterval __tv_msUnlock = (__tv_tUnlock1 - __tv_tUnlock0) * 1000.0;
    TVLogVerbose(@"unlock pixel buffer took %.3f ms", __tv_msUnlock);
#endif

#ifdef THEBOOTSTRAP
    // The standalone benchmark must be explicitly enabled when profiling.
    static const bool runProbe = getenv("TVNC_H264_PROBE") &&
                                 strcmp(getenv("TVNC_H264_PROBE"), "1") == 0;
    if (runProbe && gBytesPerPixel == 4)
        TVH264ProbeSubmit((const uint8_t *)dstBuf.data, (int)dstBuf.width, (int)dstBuf.height, dstBuf.rowBytes);
#endif

#if DEBUG
    CFAbsoluteTime __tv_tSwap0 = CFAbsoluteTimeGetCurrent();
#endif
#if defined(TV106_RFB_H264)
    const uint64_t publishStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    g135BackRotation=rotQ;
    gStampBack = {gTickStart, publishStart, 0, nullptr,
                  {gTicks.load(std::memory_order_relaxed), (uint64_t)capturer.unchangedFrames,
                   gReplaced.load(std::memory_order_relaxed)}};
    gCaptureWorkNs.fetch_add(publishStart - captureStart, std::memory_order_relaxed);
    gSourceNs.fetch_add(sourceNs, std::memory_order_relaxed);
    gRenderNs.fetch_add(capturer.lastRenderNs, std::memory_order_relaxed);
    gTransferNs.fetch_add(capturer.lastTransferNs, std::memory_order_relaxed);
    gWrapNs.fetch_add(capturer.lastWrapNs, std::memory_order_relaxed);
    gUnchangedFrames.store(capturer.unchangedFrames, std::memory_order_relaxed);
    gScaleNs.fetch_add(scaleNs, std::memory_order_relaxed);
    if (usedFastScale) gFastFrames.fetch_add(1, std::memory_order_relaxed);
    gCapturedFrames.fetch_add(1, std::memory_order_relaxed);
    if (tv114SingleViewer()) {
        if (epoch != gViewerEpoch.load()) {
            [[ScreenCapturer sharedCapturer] forceNextFrameUpdate];
            return;
        }
        gPublish.offer(epoch);
        tv114TryPublish();
        if (gPublish.pending) gDelayed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
#endif
    // Unchanged blocking publication for regular RFB and mixed sessions.
    lockAllClientsBlocking();
#if defined(TV106_RFB_H264)
    gPublishWaitNs.fetch_add(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - publishStart,
                            std::memory_order_relaxed);
    gPublished.fetch_add(1, std::memory_order_relaxed);
#endif
    swapBuffers();
    rfbMarkRectAsModified(gScreen, 0, 0, gWidth, gHeight);
    unlockAllClientsBlocking();

#if DEBUG
    CFAbsoluteTime __tv_tEnd = CFAbsoluteTimeGetCurrent();
    TVLogVerbose(@"frame summary rotQ=%d lock=%.3fms resize=%.3fms rotate=%.3fms scale/copy=%.3fms "
                 @"publish/wait=%.3fms total=%.3fms",
                 rotQ, __tv_msLock, __tv_msResize, __tv_msRotate, __tv_msScaleOrCopy,
                 (__tv_tEnd - __tv_tSwap0) * 1000.0, (__tv_tEnd - __tv_tStart) * 1000.0);
#endif
}

#pragma mark - Event Handlers

NS_INLINE NSString *keysymToString(rfbKeySym ks) {
    // Alphanumeric and basic ASCII
    if ((ks >= 0x20 && ks <= 0x7E) || ks == ' ') {
        unichar ch = (unichar)ks;
        return [NSString stringWithCharacters:&ch length:1];
    }
    switch (ks) {
    case XK_Return:
    case XK_KP_Enter:
        return @"RETURN";
    case XK_Tab:
        return @"TAB";
    case XK_Escape:
        return @"ESCAPE";
    case XK_BackSpace:
        return @"BACKSPACE";
    case XK_Delete:
        return @"FORWARDDELETE";
    case XK_Insert:
        return @"INSERT";
    case XK_Home:
        return @"HOME";
    case XK_End:
        return @"END";
    case XK_Page_Up:
        return @"PAGEUP";
    case XK_Page_Down:
        return @"PAGEDOWN";
    case XK_Left:
        return @"LEFTARROW";
    case XK_Right:
        return @"RIGHTARROW";
    case XK_Up:
        return @"UPARROW";
    case XK_Down:
        return @"DOWNARROW";
    case XK_space:
        return @" ";
    case XK_Shift_L:
        return @"LEFTSHIFT";
    case XK_Shift_R:
        return @"RIGHTSHIFT";
    case XK_Control_L:
        return @"LEFTCONTROL";
    case XK_Control_R:
        return @"RIGHTCONTROL";
    // Modifier mapping depending on scheme
    case XK_Alt_L:
        return (gModMapScheme == 1) ? @"LEFTCOMMAND" : @"LEFTALT"; // Option or Command
    case XK_Alt_R:
        return (gModMapScheme == 1) ? @"RIGHTCOMMAND" : @"RIGHTALT"; // Option or Command
    case XK_ISO_Level3_Shift:
        return @"LEFTALT"; // macOS left Option often sent as ISO_Level3_Shift
    case XK_Mode_switch:
        return @"RIGHTALT"; // Mode switch often behaves like AltGr
    case XK_Meta_L:
        return (gModMapScheme == 1) ? @"LEFTALT" : @"LEFTCOMMAND"; // Option or Command
    case XK_Meta_R:
        return (gModMapScheme == 1) ? @"RIGHTALT" : @"RIGHTCOMMAND"; // Option or Command
    case XK_Super_L:
        return @"LEFTCOMMAND"; // Treat Super as Command in both schemes
    case XK_Super_R:
        return @"RIGHTCOMMAND";
    default:
        break;
    }
    // Function keys XK_F1..XK_F24
    if (ks >= XK_F1 && ks <= XK_F24) {
        int idx = (int)(ks - XK_F1) + 1;
        return [NSString stringWithFormat:@"F%d", idx];
    }
    return nil;
}

static void kbdAddEvent(rfbBool down, rfbKeySym keySym, rfbClientPtr cl) {
    (void)cl;
    if (gViewOnly)
        return;

    STHIDEventGenerator *gen = [STHIDEventGenerator sharedGenerator];

    // Map common XF86 multimedia/brightness keysyms to iOS HID events
    switch ((unsigned long)keySym) {
    // Brightness Up/Down
    case 0x1008ff02UL: // XF86MonBrightnessUp
        if (down)
            [gen displayBrightnessIncrementDown];
        else
            [gen displayBrightnessIncrementUp];
        return;
    case 0x1008ff03UL: // XF86MonBrightnessDown
        if (down)
            [gen displayBrightnessDecrementDown];
        else
            [gen displayBrightnessDecrementUp];
        return;
    // Volume/Mute
    case 0x1008ff13UL: // XF86AudioRaiseVolume
        if (down)
            [gen volumeIncrementDown];
        else
            [gen volumeIncrementUp];
        return;
    case 0x1008ff11UL: // XF86AudioLowerVolume
        if (down)
            [gen volumeDecrementDown];
        else
            [gen volumeDecrementUp];
        return;
    case 0x1008ff12UL: // XF86AudioMute
        if (down)
            [gen muteDown];
        else
            [gen muteUp];
        return;
    // Media keys: Previous / Play-Pause / Next (use Consumer usages)
    case 0x1008ff3eUL: // Map as Previous Track (per user observation)
        if (down)
            [gen otherConsumerUsageDown:kHIDUsage_Csmr_ScanPreviousTrack];
        else
            [gen otherConsumerUsageUp:kHIDUsage_Csmr_ScanPreviousTrack];
        return;
    case 0x1008ff14UL: // XF86AudioPlay (toggle Play/Pause)
        if (down)
            [gen otherConsumerUsageDown:kHIDUsage_Csmr_PlayOrPause];
        else
            [gen otherConsumerUsageUp:kHIDUsage_Csmr_PlayOrPause];
        return;
    case 0x1008ff97UL: // Map as Next Track (per user observation)
        if (down)
            [gen otherConsumerUsageDown:kHIDUsage_Csmr_ScanNextTrack];
        else
            [gen otherConsumerUsageUp:kHIDUsage_Csmr_ScanNextTrack];
        return;
    default:
        break;
    }

    NSString *keyStr = keysymToString(keySym);
    if (gKeyEventLogging && tvncLoggingEnabled) {
        const char *mapped = keyStr ? [keyStr UTF8String] : "(nil)";
        rfbLog("[key] %s keysym=0x%lx (%lu) mapped=%s\n", down ? "down" : " up ", (unsigned long)keySym,
               (unsigned long)keySym, mapped);
    }

    if (!keyStr)
        return;

    if (down)
        [gen keyDown:keyStr];
    else
        [gen keyUp:keyStr];
}

static void kbdReleaseAllKeys(rfbClientPtr cl) {
    (void)cl;
    if (gViewOnly)
        return;

    STHIDEventGenerator *gen = [STHIDEventGenerator sharedGenerator];
    [gen releaseEveryKeys];
}

NS_INLINE CGPoint vncPointToDevicePoint(int vx, int vy) {
    // Map from VNC framebuffer space (gWidth x gHeight, post-rotation & scaling)
    // back to device capture space (portrait, gSrcWidth x gSrcHeight), inverting rotation.
    int rotQ = (gOrientationSyncEnabled ? gRotationQuad.load(std::memory_order_relaxed) : 0) & 3;

#if !TARGET_IPHONE_SIMULATOR
    // Apply user-configured rotation offset (0..3 quadrants CW)
    int effRotQ = (rotQ + gOrientationFixQuad) & 3;
#else
    int effRotQ = rotQ;
#endif

    // Dimensions of the rotated (pre-scale) stage
    int rotW = (effRotQ % 2 == 0) ? gSrcWidth : gSrcHeight;
    int rotH = (effRotQ % 2 == 0) ? gSrcHeight : gSrcWidth;

    // Undo scaling from stage(rotW x rotH) -> VNC(gWidth x gHeight)
    double sx = (gWidth > 0) ? ((double)rotW / (double)gWidth) : 1.0;
    double sy = (gHeight > 0) ? ((double)rotH / (double)gHeight) : 1.0;
    double stX = sx * (double)vx;
    double stY = sy * (double)vy;

    // Clamp to stage bounds
    if (stX < 0)
        stX = 0;
    if (stY < 0)
        stY = 0;
    if (stX > (double)(rotW - 1))
        stX = (double)(rotW - 1);
    if (stY > (double)(rotH - 1))
        stY = (double)(rotH - 1);

    // Invert rotation: stage -> source portrait space
    double dx = 0.0, dy = 0.0;
    switch (effRotQ) {
    case 0: // identity
        dx = stX;
        dy = stY;
        break;
    case 1: // 90 CW: inverse of stageX=srcH-1-srcY, stageY=srcX -> srcX=stageY; srcY=srcH-1-stageX
        dx = stY;
        dy = (double)(gSrcHeight - 1) - stX;
        break;
    case 2: // 180: srcX = srcW-1 - stageX; srcY = srcH-1 - stageY
        dx = (double)(gSrcWidth - 1) - stX;
        dy = (double)(gSrcHeight - 1) - stY;
        break;
    case 3: // 270 CW (90 CCW): inverse of stageX=srcY, stageY=srcW-1-srcX -> srcX=srcW-1-stageY; srcY=stageX
        dx = (double)(gSrcWidth - 1) - stY;
        dy = stX;
        break;
    }

    // Final clamp to device bounds
    if (dx < 0)
        dx = 0;
    if (dy < 0)
        dy = 0;
    if (dx > (double)(gSrcWidth - 1))
        dx = (double)(gSrcWidth - 1);
    if (dy > (double)(gSrcHeight - 1))
        dy = (double)(gSrcHeight - 1);

    return CGPointMake((CGFloat)dx, (CGFloat)dy);
}

#import "TVMT1.h"
@interface STHIDEventGenerator (Private)
- (void)sendContactPoints:(const CGPoint *)points phases:(const TVMTPhase *)phases;
- (void)touchDownAtPoints:(CGPoint *)locations touchCount:(NSUInteger)touchCount;
- (void)liftUpAtPoints:(CGPoint *)locations touchCount:(NSUInteger)touchCount;
- (void)_updateTouchPoints:(CGPoint *)points count:(NSUInteger)count;
@end

#define CLIENT_ID_LEN 8

// Per-client state stored in cl->clientData to avoid cross-client conflicts.
#if defined(TV106_RFB_H264)
#import "TV106RFBH264.inc"
#endif

typedef struct {
    int lastButtonMask;                // last received pointer button mask from this client
    double wheelAccumPx;               // accumulated scroll in pixels (+down, -up) for this client
    BOOL wheelFlushScheduled;          // whether a flush is pending for this client
    BOOL isRepeaterClient;             // whether this client is a repeater
    char clientId8[CLIENT_ID_LEN + 1]; // cached 8-char client id (NUL-terminated)
#if DEBUG
    uint64_t updateStartNs;
    uint64_t updateStartCpuNs;
    uint64_t statsStartNs;
    uint64_t updateWallNs;
    uint64_t updateCpuNs;
    uint64_t updateBytes;
    uint32_t updateStartBytes;
    unsigned int updateCount;
#endif
#if defined(TV106_RFB_H264)
    TV106Encoder h264;
    TV115Window h264Window;
    tv136::Metrics handoff;
    tv137::Batch trace137;
    TV139Contact contact139;  // input thread only
    bool armed139;
    tv140::Study idle140; // clientInput only, trivially zeroed
    uint64_t wire139; // atomic, observation only
    tv139::Inbox inbox139;
    tv139::Burst burst139; // output thread only
    uint32_t echo139; // updateMutex only
    TVMTFrame hand;
    CGPoint handPoints[TVMTCount];
    unsigned maxTouches;
    bool lanPasswordOK; // Only the authenticated RFB input thread reads/writes this.
    uint64_t h264TaggedTotal, h264CarriedTotal;
    unsigned h264RemotePointer, h264RemoteDown;
    uint64_t h264DownNs; // input thread only
    uint32_t sourceToken, previousSourceToken;
    unsigned samplePointer, remoteHeld;
    bool sampleHeld;
    uint64_t h264InputWorkNs;
    int h264Selected, h264Refresh, h264DecoderRecovery;
    bool h264DirectFailed;
    TV124Apple h264Apple;
    bool h264AdaptiveFailed;
    bool h264VideoClass;
    int h264OldService;
    uint64_t h264RequestNs, h264LastMeasuredRequestNs;
    uint64_t h264Attempts, h264Sent;
    uint64_t h264LastWriteNs, h264LongestSendGapNs;
    size_t h264LastPayloadBytes;
#endif
} TVClientState;

NS_INLINE TVClientState *tvGetClientState(rfbClientPtr cl) { return cl ? (TVClientState *)cl->clientData : NULL; }

#if defined(TV106_RFB_H264)
static TV115Window *tv115ForClient(rfbClientPtr cl) {
    TVClientState *client = tvGetClientState(cl);
    return client ? &client->h264Window : nullptr;
}
static uint64_t tv115Now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
#include "TV136Sender.inc"
static void tv139Unlocked(rfbClientPtr cl,uint64_t start,uint64_t end) {
    if (!g139Row.n && !g139Reports.used) return;
    auto *c=tvGetClientState(cl);
    const auto v=g139Row;
    g139Row={};
    const unsigned reports=g139Reports.used;
    if (reports) {
        @autoreleasepool {
            g139Reports.drain([](const char *line){ TVLog(@"%@",[NSString stringWithUTF8String:line]); });
        }
    }
    if (!c || !v.n || !start || end<start || v.end>end) return;
    const auto &m=v.m;
    const auto &e=m.event;
    TVLog(@"V10.43 RFB50 client=%s phase=motion139 down=%llu move=%llu size=%ux%u pos=%u frame=%llu seq=%u bytes=%u idr=%u downMoveUs=%llu dispatchUs=%llu changeUs=%lld captureUs=%llu wireUs=%llu encodeUs=%llu writeUs=%llu holdUs=%llu replaced=%llu unchanged=%llu deferred=%d lines=%u",
          c->clientId8,(unsigned long long)e.down,(unsigned long long)e.move,
          (unsigned)e.width,(unsigned)e.height,v.n,(unsigned long long)v.frame,v.seq,v.bytes,v.key,
          (e.start-e.pressedAt)/1000ULL,(m.dispatched-e.start)/1000ULL,
          v.first ? (long long)((v.first-e.start)/1000ULL) : -1LL,
          (v.src-e.start)/1000ULL,(v.wire-e.start)/1000ULL,v.enc/1000ULL,
          (v.end-v.wire)/1000ULL,(end-start)/1000ULL,
          (unsigned long long)v.replaced,(unsigned long long)v.unchanged,
          (int)TV139_DEFER,reports);
#if TV142_SHADOW
    if (v.n==1) {
        tv142::Onset sample{};
        const bool match=g142Ticks.measure(m.dispatched,v.first,sample);
        TVLog(@"V10.43 RFB50 client=%s phase=onset142 move=%llu seq=%u matched=%d ticks=%u firstDelayNs=%llu remainingNs=%llu longestNs=%llu checkNs=%llu",
            c->clientId8,(unsigned long long)e.move,v.seq,(int)match,sample.count,
            (unsigned long long)sample.firstDelay,(unsigned long long)sample.remaining,
            (unsigned long long)sample.longest,(unsigned long long)sample.check);
    }
#endif
}
// Preformat bounded, immutable messages. Never queue a client or printf arguments.
// Preserve the original immediate path for the control and any oversized line.
#define TV139_REPORT(fmt, ...) do { \
    if (tvncLoggingEnabled && (!TV139_DEFER || !g139Reports.add(fmt, __VA_ARGS__))) TVLog(@fmt, __VA_ARGS__); \
} while (0)
static void tv137Log(TVClientState *c,unsigned n,const char *rows) {
    TVLog(@"V10.43 RFB50 client=%s phase=timing137 n=%u us=%s",c->clientId8,n,rows);
}
static void tv137Released(rfbClientPtr cl,uint64_t heldNs) {
    auto *c=tvGetClientState(cl);
    if (c) c->trace137.append(g137Row,heldNs,[c](unsigned n,const char *s){tv137Log(c,n,s);});
#if TV142_SHADOW
    // This hook runs on the owning writer after unlock and the existing handoff.
    const auto p=g142Previous;
    const auto q=g142Current;
    g142Previous=q;
    if (c && tv142::adjacent(p,q)) {
        tv142::Lost d{};
        tv142::Evidence e{};
        const bool ok=g142Discard.get(d) && tv142::match(p,q,d,e);
        TVLog(@"V10.43 RFB50 client=%s phase=probe142 p=%u q=%u lost=%llu matched=%d tickNs=%lld readyNs=%lld discardNs=%lld packNs=%lld writeEndNs=%lld releaseNs=%lld",
            c->clientId8,p.seq,q.seq,(unsigned long long)(q.count-p.count),(int)ok,
            (long long)e.tick,(long long)e.ready,(long long)e.discard,(long long)e.pack,
            (long long)e.writeEnd,(long long)e.release);
    }
#endif
}
static void tv136Report(TVClientState *c,bool final) {
    if (final) c->trace137.flush([c](unsigned n,const char *s){tv137Log(c,n,s);});
    const auto &m=c->handoff;
    if (!m.count && !m.moved) return;
    TVLog(@"V10.43 RFB50 client=%s phase=handoff136 enabled=%d limitMs=19 movedTotal=%u writtenTotal=%u maxAgeMs=%.3f olderTotal=%u samplesTotal=%u capWireP95Ms=%u over33Total=%u earlyMode=%d earlyMoved=%u earlyWritten=%u final=%d",
        c->clientId8,(int)TV136_HANDOFF,m.moved,m.written,m.peakAge/1e6,m.reordered,
        m.count,m.p95(),m.over33,(int)(TV138_EARLY && TV136_HANDOFF),m.earlyMoved,m.earlyWritten,(int)final);
}
#include "TV140Idle.inc"
#include "TVMTServer.inc"
static bool tv115Allowed(void) { return tv114SingleViewer(); }
static bool tv126Enabled(rfbClientPtr cl) {
    TVClientState *client = tvGetClientState(cl);
    return client && gH264AdaptiveBitrate && tv115Allowed() &&
        !__atomic_load_n(&client->h264AdaptiveFailed, __ATOMIC_RELAXED);
}
// A marker labels a test period. It cannot generate an input event. The
// worker sending frames observes the entire run identifier atomically.
static void tv119OnMarker(rfbClientPtr cl, uint32_t token) {
    TVClientState *c = tvGetClientState(cl);
    if (!c) return;
    uint32_t old = __atomic_exchange_n(&c->sourceToken,token,__ATOMIC_RELAXED);
    if (old==token) return;
    TVLog(@"V10.43 RFB50 client=%s phase=source frame=%llu run=%u source=%s evidence=manual event=%s | %@",
        c->clientId8,(unsigned long long)__atomic_load_n(&c->h264Sent,__ATOMIC_RELAXED),
        (token ? token : old) >> 1, token & 1 ? "A11_DIRECT" : "UNMARKED",
        token & 1 ? "begin" : "end", token & 1 ? @"Bắt đầu đo A11 trực tiếp" : @"Kết thúc đo A11");
}
// reserveToAck includes encoding and the return path. Receiver hold is
// measured on the receiver clock. Neither number assumes synchronized clocks.
static void tv121OnFeedback(rfbClientPtr cl, uint32_t seq, uint64_t now, uint64_t ns, uint32_t holdUs,
                            unsigned pending, bool refresh) {
    TVClientState *c = tvGetClientState(cl);
    if (!c) return;
    if (refresh) {
        __atomic_store_n(&c->h264DecoderRecovery,1,__ATOMIC_RELEASE);
        __atomic_store_n(&c->h264Refresh,1,__ATOMIC_RELEASE);
    }
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
    // Under updateMutex. Poll occasionally for a baseline, and on delayed
    // returns. Never block on any other lock or read an unvalidated ACK.
    TV121Push &push = c->h264Window.push;
    const uint64_t started = push.writeNs[seq % TV122Slots];
    if (!refresh && !push.refreshDue && started && started <= now && cl->sock >= 0 &&
        (now-started >= 80000000ULL || tv126Recent(now,push.stall.confirmedNs,250000000ULL) ||
         !tv126Recent(now,push.link.sampleNs,250000000ULL))) {
        struct tcp_connection_info info = {};
        socklen_t len = sizeof(info);
        if (!getsockopt(cl->sock,IPPROTO_TCP,TCP_CONNECTION_INFO,&info,&len) &&
            len >= offsetof(struct tcp_connection_info,tcpi_txretransmitbytes)+sizeof(info.tcpi_txretransmitbytes) &&
            len >= offsetof(struct tcp_connection_info,tcpi_snd_sbbytes)+sizeof(info.tcpi_snd_sbbytes)) {
            const bool limited = tv129Limited(&push,now);
            const uint64_t total = info.tcpi_txretransmitbytes;
            const uint64_t delta = tv126Recent(now,push.link.sampleNs,500000000ULL) &&
                total >= push.link.total ? total-push.link.total : 0;
            const bool pressure = tv129Feedback(&push,tv126Enabled(cl),seq,now,ns,holdUs,started,
                info.tcpi_snd_sbbytes,info.tcpi_srtt,total);
            if (pressure && !limited)
                TVLog(@"V10.43 RFB50 client=%s phase=tcpGate seq=%u writeToAckMs=%.2f queueAtAck=%u smoothedMs=%u recentRetransmit=%llu limit=2",
                    c->clientId8,seq,(now-started)/1e6,(unsigned)info.tcpi_snd_sbbytes,
                    (unsigned)info.tcpi_srtt,(unsigned long long)delta);
        }
    }
#endif
    if (seq && c->echo139==seq) {
        c->echo139=0;
        const auto &flow=c->h264Window.push;
        const unsigned slot=seq % TV122Slots;
        const uint64_t at=flow.writeNs[slot];
        if (!refresh && at && now>=at && holdUs && holdUs!=UINT32_MAX)
            TVLog(@"V10.43 RFB50 client=%s phase=echo139 seq=%u bytes=%u roundUs=%llu holdUs=%u",
                  c->clientId8,seq,flow.payload[slot],(now-at)/1000ULL,holdUs);
    }
    if (seq == 1 || seq % 120 == 0 || ns >= 100000000ULL || refresh) {
        const TV121Push &flow = c->h264Window.push;
        const unsigned slot = seq % TV122Slots;
        TVLog(@"V10.43 RFB50 client=%s phase=pushAck seq=%u reserveToAckMs=%.2f receiverHoldUs=%u pending=%u refresh=%d ackBytes=%u ackIDR=%d isolated=%d",
            c->clientId8, seq, ns / 1000000.0, holdUs, pending, (int)refresh,
            flow.payload[slot], (int)flow.idr[slot], (int)(flow.isolatedNs == now));
    }
}
// The LibVNCServer input thread owns this fresh socket. No sender lock
// is held while waiting for the network, and no frame is requested.
extern "C" void tvLANServe(rfbClientPtr cl) {
    @autoreleasepool {
        TVClientState *client = tvGetClientState(cl);
        if (!client || !client->lanPasswordOK || gAttachedViewers.load() != 1 || !tvLANSocketOnWiFi(cl->sock)) {
            TVLog(@"V10.43 TVL1 phase=refused | Cần một kết nối duy nhất trên cùng mạng Wi-Fi");
            return;
        }
        TVLANLink link = {cl->sock, nullptr, nullptr, nullptr, 0, false};
        TVLANResult result;
        TVLog(@"V10.43 TVL1 client=%s phase=start", client->clientId8);
        if (!tvLANRun(&link, true, &result)) {
            const int error = errno;
            TVLog(@"V10.43 TVL1 client=%s phase=stopped errno=%d", client->clientId8, error);
            return;
        }
        TVLog(@"V10.43 TVL1 client=%s phase=done run=%08x rttMedianMs=%.2f downMbps=%.2f upMbps=%.2f",
              client->clientId8, result.run, result.medianUs / 1000., tvLANMbps(result.down), tvLANMbps(result.up));
        for (unsigned i = 0; i < 2; ++i) {
            const TVLANRate &rate = i ? result.up : result.down;
            TVLog(@"V10.43 TVL1 client=%s direction=%s bytes=%u elapsedUs=%u windows=%u lowKbps=%u maxGapUs=%u",
                  client->clientId8, i ? "A14-A11" : "A11-A14", rate.bytes, rate.elapsedUs,
                  rate.windows, rate.lowKbps, rate.maxGapUs);
        }
    }
}

#include "TV115Hooks.inc"
#include "TV122Wake.inc"

// Called only with sendMutex held, before marking the changed frame dirty.
// Never wait on updateMutex on the capture thread. No timer holds a client.
static void tv122CheckFeedback(rfbClientPtr cl) {
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
    if (cl->sock < 0 || pthread_mutex_trylock(&cl->updateMutex) != 0) return;
    const uint64_t now = tv115Now();
    TV115Window *w = tv115ForClient(cl);
    // Sample only on a changed capture, with both locks already held.
    // The current front has just replaced all older unsent captures.
    const bool probe = w && tv131Due(&w->push,now) && tv126Enabled(cl) &&
        tvGetClientState(cl)->h264.rate.bps > TV117FullRate &&
        !cl->newFBSizePending && cl->preferredEncoding == 50 && !w->count &&
        cl->scaledScreen == cl->screen && sraRgnEmpty(cl->requestedRegion);
    if (w && (probe || tv122Due(&w->push,now))) {
        struct tcp_connection_info info = {};
        socklen_t len = sizeof(info);
        const bool valid = getsockopt(cl->sock,IPPROTO_TCP,TCP_CONNECTION_INFO,&info,&len)==0 &&
            len >= offsetof(struct tcp_connection_info,tcpi_snd_sbbytes)+sizeof(info.tcpi_snd_sbbytes);
        const int64_t queued = valid ? (int64_t)info.tcpi_snd_sbbytes : -1;
        const uint32_t seq = w->push.last;
        const uint64_t age = now-w->push.reservedNs[w->push.head];
        const unsigned depth = w->push.pending;
        const bool stalled = probe && tv131Probe(&w->push,now,queued);
        const bool early = queued == 0 && depth == TV121MaxPending &&
            (age < 60000000ULL || now-w->push.writeNs[seq % TV122Slots] < 20000000ULL) &&
            tv132LightWindow(&w->push,now);
        const bool granted = tv122Wake(cl,w,now,queued);
        pthread_mutex_unlock(&cl->updateMutex);
        if (stalled)
            TVLog(@"V10.43 RFB50 phase=queueGuard oldestSeq=%u lastSeq=%u oldestMs=%.2f stalledBytes=%lld pendingBefore=%u smallQueue=%d",
                seq-depth+1u, seq, age/1000000.0, (long long)queued, depth, (int)(queued < 24*1024));
        if (granted || (age>=120000000ULL && age<155000000ULL))
            TVLog(@"V10.43 RFB50 phase=gate lastSeq=%u oldestMs=%.2f tcpQueueBytes=%lld extra=%d pendingBefore=%u earlyWake=%d",
                seq, age/1000000.0, (long long)queued, (int)granted, depth, (int)(granted && early));
        return;
    }
    pthread_mutex_unlock(&cl->updateMutex);
#endif
}

extern "C" void tv106ResetH264(rfbClientPtr cl) {
    if (TVClientState *client = tvGetClientState(cl))
        tv106ResetEncoder(&client->h264);
}

extern "C" void tv111SetH264Selected(rfbClientPtr cl, rfbBool selected) {
    if (TVClientState *client = tvGetClientState(cl)) {
        const int next = selected != 0;
        const int previous = __atomic_exchange_n(&client->h264Selected, next, __ATOMIC_RELAXED);
        if (next != previous) {
            gViewerEpoch.fetch_add(1);
            gH264Viewers.fetch_add(next - previous);
#if defined(SO_NET_SERVICE_TYPE) && defined(NET_SERVICE_TYPE_VI)
            // Best effort only. Preserve the prior class when returning to normal RFB.
            if (next && gH264LowDelay && cl->sock >= 0 && !client->h264VideoClass) {
                socklen_t len = sizeof(client->h264OldService);
                const int video = NET_SERVICE_TYPE_VI;
                client->h264VideoClass =
                    getsockopt(cl->sock, SOL_SOCKET, SO_NET_SERVICE_TYPE, &client->h264OldService, &len) == 0 &&
                    len == sizeof(int) &&
                    setsockopt(cl->sock, SOL_SOCKET, SO_NET_SERVICE_TYPE, &video, sizeof(video)) == 0;
                TVLog(@"V10.43 RFB50 client=%s phase=transport videoClass=%d", client->clientId8, (int)client->h264VideoClass);
            } else if (!next && client->h264VideoClass && cl->sock >= 0) {
                if (setsockopt(cl->sock, SOL_SOCKET, SO_NET_SERVICE_TYPE, &client->h264OldService, sizeof(int)) == 0)
                    client->h264VideoClass = false;
            }
#endif
            if (next) __atomic_store_n(&client->h264Refresh, 1, __ATOMIC_RELEASE);
        }
    }
}

extern "C" int tv111H264Defer(rfbClientPtr cl) {
    TVClientState *client = tvGetClientState(cl);
    if (!client || !__atomic_load_n(&client->h264Selected, __ATOMIC_RELAXED)) return -1;
    // A single full-screen H.264 update never benefits from batching rectangles.
    if (tv114SingleViewer()) return 0;
    return gH264LowDelay ? MIN(1, cl->screen->deferUpdateTime) : cl->screen->deferUpdateTime;
}

// The output thread records its waits while holding this client's send lock.
extern "C" void tv111SenderTiming(rfbClientPtr cl, uint64_t deferNs, uint64_t lockNs) {
    // Existing LibVNCServer hook, immediately after LOCK, excluding lock wait.
    g135Span={};
    g137Row.frame=0;
    g139Row={};
    g139Reports.used=0;
#if TV142_SHADOW
    g142Current={};
#endif
    g135Span.start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    g135Span.epoch=gViewerEpoch.load();
    if (TVClientState *client = tvGetClientState(cl)) {
        client->h264.deferNs = deferNs;
        client->h264.sendLockNs = lockNs;
    }
}

static void tv112UpdateRequested(rfbClientPtr cl, rfbFramebufferUpdateRequestMsg *request) {
    TVClientState *client = tvGetClientState(cl);
    if (!client || !__atomic_load_n(&client->h264Selected, __ATOMIC_RELAXED)) return;
    if (!request->incremental) {
        // A normal non-incremental RFB refresh can recover lost decoder state.
        __atomic_store_n(&client->h264Refresh, 1, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&client->h264RequestNs, clock_gettime_nsec_np(CLOCK_UPTIME_RAW), __ATOMIC_RELAXED);
    }
}

// Both times are measured by the sender. Only the matched, single-viewer
// TVW2 path knows which previous payload a late request could refer to.
static bool tv117Enabled(TVClientState *client, bool tagged) {
    return gH264AdaptiveBitrate && tagged && tv114SingleViewer() &&
        !__atomic_load_n(&client->h264AdaptiveFailed, __ATOMIC_RELAXED);
}

// A failed encoder can fall back to the original 3 Mbps for this client
// only. User opt-out and legacy negotiation still use the selected average.
static unsigned tv127Ceiling(TVClientState *client) {
    return __atomic_load_n(&client->h264AdaptiveFailed, __ATOMIC_RELAXED) ? TV117FullRate : gH264TargetBps;
}

// A queued probe is a sender observation, never an ACK. Only the writer
// applies it, once, before encoding the current front. Never discard a
// completed H.264 reference frame. A rejected update keeps the current rate.
static void tv131BeforeEncode(TVClientState *client, uint64_t now) {
    TV106Encoder &enc = client->h264;
    const TV115Window &window = client->h264Window;
    const TV126Signal &signal = window.signal;
    if (!window.pushing || !signal.stalledBytes || !enc.encoder ||
        !tv126Current(&signal,now,enc.rate.changedMs)) return;
    TV117Rate candidate = enc.rate;
    const unsigned oldRate = candidate.bps;
    const bool small = signal.stalledBytes < 24u*1024u;
    const unsigned next = tv131Backoff(candidate,now/1000000ULL,small);
    if (next == oldRate) return;
    NSNumber *value = @(next);
    const OSStatus status = VTSessionSetProperty(enc.encoder, kVTCompressionPropertyKey_AverageBitRate,
                                                  (__bridge CFNumberRef)value);
    if (status == noErr) enc.rate = candidate;
    TVLog(@"V10.43 RFB50 client=%s phase=rate frame=%llu oldBps=%u targetBps=%u status=%d preEncode=1 oldestSeq=%u stalledBytes=%u signalAgeMs=%.2f selectedBps=%u smallQueue=%d",
          client->clientId8,(unsigned long long)(client->h264Attempts+1),oldRate,next,(int)status,
          signal.seq,signal.stalledBytes,(now-signal.sampleNs)/1e6,gH264TargetBps,(int)small);
}

static void tv117AfterWrite(TVClientState *client, bool tagged, bool sustained, uint64_t frame, size_t bytes,
                            uint64_t now, uint64_t writeNs, uint64_t waitNs) {
    TV106Encoder &enc = client->h264;
    const bool enabled = tv117Enabled(client, tagged);
    const TV115Window &window = client->h264Window;
    const bool receiverSlow = enabled && window.pushing && !window.signal.stalledBytes &&
        tv126Current(&window.signal, now, enc.rate.changedMs);
    const unsigned oldRate = enc.rate.bps;
    const unsigned next = tv117Observe(enc.rate, enabled, now / 1000000ULL, bytes,
                                       writeNs / 1000000ULL, waitNs / 1000000ULL,
                                       receiverSlow || sustained, tv127Ceiling(client), window.pushing,
                                       window.pendingLimit == 2 || window.signal.stalledBytes != 0);
    if (receiverSlow) {
        TVLog(@"V10.43 RFB50 client=%s phase=delivery frame=%llu ackSeq=%u receiverHoldUs=%u ageMs=%.2f depth=%u limit=%u oldBps=%u proposedBps=%u tcpSignal=%d",
            client->clientId8, (unsigned long long)frame, window.signal.seq, window.signal.holdUs,
            (now - window.signal.sampleNs) / 1000000.0, window.depth, window.pendingLimit, oldRate, next, (int)window.signal.tcp);
    }
    if (next == oldRate) return;
    NSNumber *value = @(next);
    const OSStatus status = VTSessionSetProperty(enc.encoder, kVTCompressionPropertyKey_AverageBitRate,
                                                  (__bridge CFNumberRef)value);
    TVLog(@"V10.43 RFB50 client=%s phase=rate frame=%llu oldBps=%u targetBps=%u status=%d writeMs=%.2f waitMs=%.2f receiverSlow=%d sustained=%d selectedBps=%u gentleRise=%d",
        client->clientId8, (unsigned long long)frame, oldRate, next, (int)status,
        writeNs / 1000000.0, waitNs / 1000000.0, (int)receiverSlow, (int)sustained, gH264TargetBps,
        (int)(oldRate >= TV117FullRate && next == oldRate+250000 && enc.rate.jitterMs &&
              now/1000000ULL-enc.rate.jitterMs < 6000));
    if (status != noErr) {
        __atomic_store_n(&client->h264AdaptiveFailed, true, __ATOMIC_RELAXED);
        enc.rate.bps = oldRate;
        // If we cannot restore the default, the next update starts with a
        // fresh baseline IDR. No retry, frame replacement or second write here.
        if (oldRate != TV117FullRate) tv106ResetEncoder(&enc);
    }
}

// Called only by the patched LibVNCServer rectangle writer, with the send lock held.
extern "C" int tv106WriteH264(rfbClientPtr cl, int width, int height) {
    @autoreleasepool {
        TVClientState *client = tvGetClientState(cl);
        if (!client || cl->screen->bitsPerPixel != 32) return 0;
        BOOL reset = NO;
        const TV115Window &window = client->h264Window;
        // Only a full window can make us wait for feedback. Exclude time
        // spent waiting for a screen change from the bitrate controller.
        const uint64_t requestNs = window.pushing ? window.resumedNs :
            window.tagged ? window.active.receivedNs :
            __atomic_load_n(&client->h264RequestNs, __ATOMIC_RELAXED);
        const TV129Stamp stamp = window.pushing ? tv129Front(cl->screen->frameBuffer) : TV129Stamp{};
        const uint64_t previousWriteNs = client->h264LastWriteNs;
        const uint64_t encodeStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        const bool measuredRequest = requestNs && requestNs <= encodeStart &&
                                     requestNs != client->h264LastMeasuredRequestNs;
        if (measuredRequest) client->h264LastMeasuredRequestNs = requestNs;
        const bool refresh = __atomic_exchange_n(&client->h264Refresh, 0, __ATOMIC_ACQ_REL) != 0;
        const uint64_t waitNs = previousWriteNs && measuredRequest && requestNs > previousWriteNs
            ? requestNs - previousWriteNs : 0;
        const bool adaptive = tv117Enabled(client, window.tagged);
        if (adaptive && window.pushing && !refresh) tv131BeforeEncode(client,encodeStart);
        TV106EncodeTiming timing = {};
        const int fps = gFpsPref >= 60 ? 60 : 30;
        // Reuse the current average across profile changes and IDR retries.
        const unsigned targetBps = adaptive && client->h264.rate.bps ?
            client->h264.rate.bps : tv127Ceiling(client);
        const bool single = tv114SingleViewer();
        const bool full = gScale == 1.0 && gNativeMode != TV123Classic;
        // A TVP1 refresh indicates decoder recovery. A normal non-incremental
        // request (start, rotation) is not a decoder failure.
        const bool recovery = __atomic_exchange_n(&client->h264DecoderRecovery,0,__ATOMIC_ACQ_REL) != 0;
        const bool blocked = full && gNativeBlockedEpoch.load()==gViewerEpoch.load();
        if ((recovery || blocked) && client->h264.appleLL) {
            client->h264DirectFailed = true;
            if (single) gNativeBlockedEpoch.store(gViewerEpoch.load());
            TVLog(@"V10.43 RFB50 client=%s phase=encoderFallback reason=%s to=A",
                  client->clientId8,recovery ? "decoderRefresh" : "metalUnavailable");
            tv106ResetEncoder(&client->h264);
        }
        CVPixelBufferRef direct = !client->h264DirectFailed && single && !blocked
            ? tv122CopyFront(cl->screen->frameBuffer,width,height) : NULL;
        TV124Apple &apple = client->h264Apple;
        const bool ready = tv124Ready(apple,width,height);
        const bool appleLL = ready && tv123LowLatency(gNativeMode,full,single,client->h264DirectFailed,
                                              direct!=NULL,client->h264.appleLL);
        // TVP1 always has a 16-byte tagged prefix and a single H.264 rectangle.
        const size_t headroom = window.pushing ? 16u + sz_rfbFramebufferUpdateRectHeader + 8u : 0u;
        // Snapshot once, before encoding. Do not block or read input-owned
        // objects from the sender. A missed snapshot leaves the original key policy.
        tv139::Mark mark141{};
        tv141::Hint hint141{};
        if (g135Span.start && window.pushing && single && full && direct && appleLL &&
            gNativeMode==TV123Apple && fps==60 && gH264LowDelay && targetBps==10000000u &&
            !refresh && !recovery && stamp.source && stamp.source<=stamp.ready &&
            stamp.ready<=stamp.published && stamp.published<=encodeStart &&
            client->inbox139.peek(mark141) && mark141.quality && mark141.epoch==g135Span.epoch &&
            mark141.event.width==width && mark141.event.height==height &&
            mark141.dispatched && mark141.dispatched<=stamp.source &&
            stamp.source-mark141.dispatched<=1500*tv139::ms)
            hint141={true,mark141.event.move,mark141.quality,previousWriteNs};
        NSMutableData *payload = tv106Encode(&client->h264, direct, cl->screen->frameBuffer,
            cl->screen->paddedWidthInBytes, width, height, fps, targetBps, refresh, adaptive, waitNs, appleLL, &reset, &timing,headroom,hint141);
        const unsigned drops = timing.appleDrops;
        const bool keyDrop = timing.forcedDrop;
        if (drops) {
            apple.drops += drops;
            if (drops == 2) {
                // Both C attempts were explicitly dropped. Keep Metal usable.
                // Change profile on this exact image with an independent IDR.
                tv124Backoff(apple);
                const TV106EncodeTiming previous = timing;
                timing = {};
                payload = tv106Encode(&client->h264, direct, cl->screen->frameBuffer,
                    cl->screen->paddedWidthInBytes,width,height,fps,targetBps,true,adaptive,0,false,&reset,&timing,headroom);
                timing.totalNs += previous.totalNs;
                timing.copyNs += previous.copyNs;
                timing.vtNs += previous.vtNs;
                timing.packNs += previous.packNs;
            }
            if (keyDrop || drops == 2 || !payload || apple.drops <= 8 || apple.drops % 120 == 0)
                TVLog(@"V10.43 RFB50 client=%s phase=appleDrop frame=%llu seq=%u drops=%u result=%s cooldown=%u strikes=%u forced=%d",
                    client->clientId8,(unsigned long long)(client->h264Attempts+1),window.pushing ? window.active.id : 0u,
                    drops,!payload ? "error" : drops == 2 ? "baselineIDR" : "retryOK",apple.cooldown,apple.strikes,(int)keyDrop);
        }
        const bool hadDirect = direct != NULL;
        const bool directUsed = hadDirect && payload;
        if (direct) CVPixelBufferRelease(direct);
        if (directUsed) gMetalEncoded.fetch_add(1,std::memory_order_relaxed);
        if (!payload && (hadDirect || appleLL)) {
            // No bytes sent. Retry the *same* frame using its tight mirror
            // and an independent Baseline IDR. Latch the fallback per client.
            client->h264DirectFailed = true;
            if (full && single) gNativeBlockedEpoch.store(gViewerEpoch.load());
            TVLog(@"V10.43 RFB50 client=%s phase=encoderFallback reason=encode appleLL=%d to=A",
                  client->clientId8,(int)appleLL);
            tv106ResetEncoder(&client->h264);
            timing = {};
            payload = tv106Encode(&client->h264, NULL, cl->screen->frameBuffer,
                cl->screen->paddedWidthInBytes,width,height,fps,targetBps,true,adaptive,0,false,&reset,&timing,headroom);
        }
        if (!payload && targetBps != TV117FullRate) {
            // No bytes sent. Try the same image once with a baseline IDR.
            __atomic_store_n(&client->h264AdaptiveFailed, true, __ATOMIC_RELAXED);
            TVLog(@"V10.43 RFB50 client=%s phase=bitrateFallback selectedBps=%u attemptedBps=%u targetBps=%u",
                  client->clientId8, gH264TargetBps, targetBps, TV117FullRate);
            tv106ResetEncoder(&client->h264);
            timing = {};
            payload = tv106Encode(&client->h264, NULL, cl->screen->frameBuffer,
                cl->screen->paddedWidthInBytes, width, height, fps, TV117FullRate, true, false, 0, false, &reset, &timing,headroom);
        }
        if (!payload) {
            TVLog(@"V10.43 RFB50 client=%s fallback=raw reason=encode", client->clientId8);
            tv106ResetEncoder(&client->h264);
            return 0;
        }
        if (payload.length <= headroom) return 0;
        const size_t payloadBytes = payload.length - headroom;
        const uint64_t assembleStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        rfbFramebufferUpdateRectHeader rect = {};
        rect.r.w = htons((uint16_t)width);
        rect.r.h = htons((uint16_t)height);
        rect.encoding = htonl(50);
        uint32_t wire[2] = { htonl((uint32_t)payloadBytes), htonl(reset ? 1 : 0) };
        // Keep the RFB update prefix and H.264 rectangle together under
        // rfbWriteExact's output lock. Preserve the prefix on encode fallback.
        uint8_t prefix[16];
        uint32_t serviceUs = 0;
        const bool tagged = tv115Prefix(&window, cl->updateBuf, cl->ublen, tv115Now(), prefix, &serviceUs);
        if (window.pushing && !tagged) return 0;  // disarm and use the original Raw prefix
        const size_t prefixLength = tagged ? sizeof(prefix) : (size_t)cl->ublen;
        NSMutableData *update = payload;
        if (headroom) {
            if (!tv130Packet((uint8_t *)update.mutableBytes, headroom, prefix,
                             &rect, sz_rfbFramebufferUpdateRectHeader, wire)) return 0;
        } else {
            update = [NSMutableData dataWithCapacity:prefixLength + sizeof(rect) + sizeof(wire) + payloadBytes];
            if (tagged) [update appendBytes:prefix length:sizeof(prefix)];
            else [update appendBytes:cl->updateBuf length:cl->ublen];
            [update appendBytes:&rect length:sz_rfbFramebufferUpdateRectHeader];
            [update appendBytes:wire length:sizeof(wire)];
            [update appendData:payload];
        }
        uint64_t frame = ++client->h264Attempts;
        // Timestamp the corresponding reservation without waiting for the
        // input thread. A missed stamp just disables this TCP sample.
        tv139::Mark onset{};
        unsigned index139=0;
        if (g135Span.start && window.pushing && single && full && !reset && directUsed &&
            client->h264.appleLL && gNativeMode==TV123Apple && stamp.source &&
            stamp.source<=stamp.ready && stamp.ready<=stamp.published && stamp.published<=encodeStart &&
            client->inbox139.peek(onset))
            index139=client->burst139.take(onset,g135Span.epoch,width,height,stamp.source);
        const bool stampLock = window.pushing && pthread_mutex_trylock(&cl->updateMutex) == 0;
        const uint64_t beforeWrite = tv115Now();
        if (stampLock) {
            TV121Push &push = client->h264Window.push;
            tv130Stamp(&push,window.active.id,beforeWrite,(uint32_t)payloadBytes,timing.idr);
            if (index139==1 && push.writeNs[window.active.id%TV122Slots]==beforeWrite)
                client->echo139=window.active.id;
            pthread_mutex_unlock(&cl->updateMutex);
        }
        errno = 0;
        if (rfbWriteExact(cl, (const char *)update.bytes, (int)update.length) <= 0) {
            const int error = errno;
            double elapsedMs = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - beforeWrite) / 1000000.0;
            TVLog(@"V10.43 RFB50 client=%s phase=write frame=%llu payload=%zu updateBytes=%zu writeMs=%.2f errno=%d",
                client->clientId8, (unsigned long long)frame, payloadBytes, update.length, elapsedMs, error);
            return -1;
        }
        cl->ublen = 0;
        rfbStatRecordEncodingSent(cl, 50, (int)payloadBytes + 20, width * height * 4);
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        __atomic_store_n(&client->wire139,now,__ATOMIC_RELAXED);
        // Also sample positions 9..16 so moving a spike to frame 9 is visible.
        const auto &q141=timing.key141;
        if (q141.pos)
            TV139_REPORT("V10.43 RFB50 client=%s phase=key141 move=%llu quality=%u pos=%u seq=%u frame=%llu due=%u force=%u defer=%u pay=%u idr=%u bytes=%u gapUs=%llu encUs=%llu writeUs=%llu bps=%u drops=%u",
                client->clientId8,(unsigned long long)q141.move,q141.trial,q141.pos,window.active.id,
                (unsigned long long)frame,(unsigned)q141.due,(unsigned)q141.force,(unsigned)q141.defer,
                (unsigned)q141.pay,(unsigned)timing.idr,(unsigned)payloadBytes,
                previousWriteNs && now>previousWriteNs ? (now-previousWriteNs)/1000ULL : 0ULL,
                timing.totalNs/1000ULL,(now-beforeWrite)/1000ULL,targetBps,drops);
        if (index139) {
            const uint64_t first=g139History.first(onset.dispatched,stamp.source);
            g139Row={onset,first,stamp.source,beforeWrite,now,timing.totalNs,frame,
                     stamp.counters.replaced,stamp.counters.unchanged,
                     window.active.id,index139,(unsigned)payloadBytes,(unsigned)timing.idr};
        }
        if (g135Span.start && width==2208 && height==1242 && single && full &&
            directUsed && tagged && window.pushing && client->h264.appleLL &&
            gNativeMode==TV123Apple && !recovery && !drops && !reset) {
            g135Span.submit=timing.submit135Ns;
            g135Span.finish=timing.finish135Ns;
            g135Span.drains=timing.drains135;
            g135Span.write=now-beforeWrite;
            g135Span.valid=true;
        }
        if (client->h264LastWriteNs) {
            uint64_t gap = now - client->h264LastWriteNs;
            if (gap > client->h264LongestSendGapNs) client->h264LongestSendGapNs = gap;
        }
        __atomic_fetch_add(&client->h264Sent,1ULL,__ATOMIC_RELAXED);
        tv124Sent(apple,client->h264.appleLL,drops == 1);
        client->h264LastWriteNs = now;
        client->h264LastPayloadBytes = payloadBytes;
        if (tagged && window.pushing) {
            const uint32_t seq = window.active.id;
            if (seq == 1 || window.depth == TV122Slots || seq % 120 == 0 || waitNs >= 80000000ULL ||
                now - beforeWrite >= 33000000ULL || serviceUs >= 80000 || reset)
                TVLog(@"V10.43 RFB50 client=%s phase=push frame=%llu seq=%u depth=%u ackWaitMs=%.2f serviceUs=%u writeMs=%.2f payload=%zu reset=%d limit=%u",
                    client->clientId8, (unsigned long long)frame, seq, window.depth, waitNs / 1000000.0,
                    serviceUs, (now - beforeWrite) / 1000000.0, payloadBytes, (int)reset, window.pendingLimit);
        } else if (tagged) {
            ++client->h264TaggedTotal;
            if (window.carried) ++client->h264CarriedTotal;
            const double returnMs = previousWriteNs && requestNs > previousWriteNs
                ? (requestNs - previousWriteNs) / 1000000.0 : 0;
            if (client->h264TaggedTotal == 1 || frame % 120 == 0 || returnMs >= 80 ||
                serviceUs >= 80000 || now - beforeWrite >= 33000000ULL) {
                TVLog(@"V10.43 RFB50 client=%s phase=window frame=%llu request=%u queuedNext=%d returnMs=%.2f requestToEncodeMs=%.2f serviceUs=%u writeMs=%.2f",
                    client->clientId8, (unsigned long long)frame, window.active.id, (int)window.carried,
                    returnMs, (encodeStart - requestNs) / 1000000.0, serviceUs, (now - beforeWrite) / 1000000.0);
            }
        }
        const uint64_t gapNs = previousWriteNs ? now - previousWriteNs : 0;
        const bool traced = stamp.source && stamp.ready >= stamp.source && stamp.published >= stamp.ready &&
            window.active.receivedNs >= stamp.published && encodeStart >= window.active.receivedNs;
        if (traced && width==2208 && height==1242 && full && single &&
            gNativeMode==TV123Apple && window.pushing && tagged && !reset) {
            auto &m=client->handoff;
            const unsigned written=m.written, earlyWritten=m.earlyWritten;
            m.sent(stamp.source,beforeWrite);
            // Same successful-write population as handoff136. The first exact
            // source match changes m.written. A later repeat is not a new swap.
            if (g135Span.start && beforeWrite>=encodeStart) {
#if TV142_SHADOW
                if (g135Span.valid && timing.packEnd142)
                    g142Current={g135Span.epoch,stamp.counters.replaced,stamp.source,timing.packEnd142,
                        now,0,frame,window.active.id,gRotationQuad.load(std::memory_order_relaxed)&3};
#endif
                g137Row={frame,stamp.counters,window.active.id,
                    tv137::flags(written!=m.written,g135Span.valid,drops!=0,timing.idr,
                        beforeWrite-stamp.source,timing.packSeen137,timing.drains135!=0,gapNs,
                        stamp.published-stamp.source) | (earlyWritten!=m.earlyWritten ? (unsigned)tv137::earlySwap : 0u),
                    tv137::us(stamp.ready-stamp.source),tv137::us(stamp.published-stamp.ready),
                    tv137::us(window.active.receivedNs-stamp.source),tv137::us(beforeWrite-stamp.source),
                    tv137::us(timing.totalNs),tv137::us(timing.submit135Ns),tv137::us(timing.finish135Ns),
                    tv137::us(timing.afterPack137Ns),tv137::us(now-beforeWrite),tv137::us(gapNs)};
            }
            if (m.count%120==0) tv136Report(client,false);
        }
        if (reset || (window.pushing ? window.active.id : frame)%120==0 || gapNs>=120000000ULL || timing.totalNs>=33000000ULL ||
            waitNs>=80000000ULL || now-beforeWrite>=33000000ULL) {
            TVLog(@"V10.43 RFB50 client=%s phase=framePath frame=%llu seq=%u requested=%d appleLL=%d direct=%d gapMs=%.2f waitMs=%.2f copyMs=%.2f vtMs=%.2f encodeMs=%.2f writeMs=%.2f payload=%zu idr=%d capToReadyMs=%.3f readyToPublishMs=%.3f publishToEncodeMs=%.3f capToReserveMs=%.3f capToWireMs=%.3f",
                client->clientId8,(unsigned long long)frame,tagged && window.pushing ? window.active.id : 0u,
                gNativeMode,(int)client->h264.appleLL,(int)directUsed,gapNs/1e6,waitNs/1e6,
                timing.copyNs/1e6,timing.vtNs/1e6,timing.totalNs/1e6,(now-beforeWrite)/1e6,
                payloadBytes,(int)timing.idr,
                traced ? (stamp.ready-stamp.source)/1e6 : -1.0,
                traced ? (stamp.published-stamp.ready)/1e6 : -1.0,
                traced ? (encodeStart-stamp.published)/1e6 : -1.0,
                traced ? (window.active.receivedNs-stamp.source)/1e6 : -1.0,
                traced ? (beforeWrite-stamp.source)/1e6 : -1.0);
        }
        if (frame == 1 || frame % 120 == 0 || timing.idr || payloadBytes > 48u * 1024u) {
            TVLog(@"V10.43 RFB50 client=%s phase=sent frame=%llu payload=%zu reset=%d idr=%d encodeMs=%.2f writeMs=%.2f",
                client->clientId8, (unsigned long long)frame, payloadBytes, (int)reset, (int)timing.idr,
                timing.totalNs / 1000000.0, (now - beforeWrite) / 1000000.0);
        }
        uint64_t captured = gCapturedFrames.load(std::memory_order_relaxed);
        const uint64_t captureWork = gCaptureWorkNs.load(std::memory_order_relaxed);
        const uint64_t publishWait = gPublishWaitNs.load(std::memory_order_relaxed);
        const uint64_t source = gSourceNs.load(std::memory_order_relaxed);
        const uint64_t render = gRenderNs.load(std::memory_order_relaxed);
        const uint64_t transfer = gTransferNs.load(std::memory_order_relaxed);
        const uint64_t wrap = gWrapNs.load(std::memory_order_relaxed);
        const uint64_t unchanged = gUnchangedFrames.load(std::memory_order_relaxed);
        const uint64_t scale = gScaleNs.load(std::memory_order_relaxed);
        const uint64_t fast = gFastFrames.load(std::memory_order_relaxed);
        const uint64_t box = gBoxFrames.load(std::memory_order_relaxed);
        const uint64_t ticks = gTicks.load(std::memory_order_relaxed);
        const uint64_t late = gLateTicks.load(std::memory_order_relaxed);
        const uint64_t wakes = gWakePublished.load(std::memory_order_relaxed);
        const uint64_t published = gPublished.load(std::memory_order_relaxed);
        const uint64_t delayed = gDelayed.load(std::memory_order_relaxed);
        const uint64_t replaced = gReplaced.load(std::memory_order_relaxed);
        TV106Encoder &stats = client->h264;
        bool sustained = false;
        if (reset) {
            client->samplePointer = __atomic_load_n(&client->h264RemotePointer,__ATOMIC_RELAXED);
            client->previousSourceToken = __atomic_load_n(&client->sourceToken,__ATOMIC_RELAXED);
            client->sampleHeld = __atomic_load_n(&client->remoteHeld,__ATOMIC_RELAXED) != 0;
            stats.ticksStart = ticks;
            stats.lateStart = late;
            stats.wakeStart = wakes;
            stats.publishStart = published;
            stats.delayedStart = delayed;
            stats.replacedStart = replaced;
            stats.sourceStart = source;
            stats.renderStart = render;
            stats.transferStart = transfer;
            stats.wrapStart = wrap;
            stats.unchangedStart = unchanged;
            stats.scaleStart = scale;
            stats.fastStart = fast;
            stats.boxStart = box;
            stats.encodeStartCount = stats.frames;
            stats.windowStart = now;
            stats.captureStart = captured;
            stats.captureWorkStart = captureWork;
            stats.publishWaitStart = publishWait;
            client->h264LongestSendGapNs = 0;
            TVLog(@"V10.43 RFB50 client=%s phase=context size=%dx%d frames=%u videoFPS=%d lowDelay=%d viewOnly=%d fastScaleEnabled=%d selectedBps=%u keySeconds=%d keyCeiling=%d latestOnly=%d sourceSize=%dx%d adaptive=%d targetBps=%u",
                client->clientId8, width, height, stats.frames, fps, gH264LowDelay, cl->viewOnly || gViewOnly,
                gH264FastScale && fps == 60, gH264TargetBps,
                tv114KeySeconds(fps, gH264LowDelay), stats.keyCeiling, (int)tv114SingleViewer(), gSrcWidth, gSrcHeight,
                (int)tv117Enabled(client, tagged), stats.rate.bps);
        } else {
            stats.windowFrames++;
            if (timing.inlineOutput) ++stats.windowInline;
            if (waitNs >= 80000000ULL) ++stats.windowBlocked;
            if (timing.totalNs > 1000000000ULL/(unsigned)fps) ++stats.windowOver;
            if (traced) {
                if (encodeStart-stamp.ready >= 33000000ULL) ++stats.windowOld;
                stats.windowMaxAge = MAX(stats.windowMaxAge, beforeWrite-stamp.source);
                stats.windowMaxPublish = MAX(stats.windowMaxPublish, stamp.published-stamp.ready);
                stats.windowMaxQueue = MAX(stats.windowMaxQueue, encodeStart-stamp.published);
            }
            if (window.pushing && window.depth >= window.pendingLimit) ++stats.windowFull;
            tv123Observe(stats.encodeTimes,timing.totalNs,directUsed);
            stats.windowBytes += update.length;
            stats.windowEncode += timing.totalNs;
            stats.windowCopy += timing.copyNs;
            stats.windowVT += timing.vtNs;
            stats.windowPack += timing.packNs;
            stats.windowAssemble += beforeWrite - assembleStart;
            stats.windowIDRs += timing.idr;
            if (timing.postponed && !timing.idr) ++stats.windowPostponed;
            if (timing.idr) stats.windowLargestIDR = MAX(stats.windowLargestIDR, (size_t)payloadBytes);
            if (payloadBytes >= 65536) stats.windowLarge++;
            stats.windowMaxWrite = MAX(stats.windowMaxWrite, now - beforeWrite);
            stats.windowLargestAU = MAX(stats.windowLargestAU, (size_t)payloadBytes);
            if (measuredRequest) {
                stats.windowRequests++;
                if (previousWriteNs && requestNs < previousWriteNs) stats.windowEarly++;
                stats.windowRequestMax = MAX(stats.windowRequestMax, encodeStart - requestNs);
                if (previousWriteNs && requestNs >= previousWriteNs && requestNs - previousWriteNs > stats.windowReturnMax) {
                    stats.windowReturnMax = requestNs - previousWriteNs;
                    stats.windowReturnFrame = frame - 1;
                }
            }
            stats.windowWrite += now - beforeWrite;
            stats.windowDefer += stats.deferNs;
            stats.windowSendLock += stats.sendLockNs;
            double seconds = (now - stats.windowStart) / 1000000000.0;
            if (seconds >= 2.0) {
                sustained = tv127Pressure(stats.rate, window.pushing && tv117Enabled(client, tagged),
                    stats.windowStart, seconds, captured - stats.captureStart, stats.windowFrames,
                    stats.windowFull, stats.windowEncode, client->h264LongestSendGapNs);
                TV139_REPORT("V10.43 RFB50 client=%s phase=stats frame=%llu captureFPS=%.1f sendFPS=%.1f encodeMs=%.2f writeMs=%.2f Mbps=%.2f longestSendGapMs=%.0f captureWorkMs=%.2f publishWaitMs=%.2f deferMs=%.2f sendLockMs=%.2f",
                    client->clientId8, (unsigned long long)frame, (captured - stats.captureStart) / seconds, stats.windowFrames / seconds,
                    stats.windowEncode / (stats.windowFrames * 1000000.0), stats.windowWrite / (stats.windowFrames * 1000000.0),
                    stats.windowBytes * 8.0 / (seconds * 1000000.0), client->h264LongestSendGapNs / 1000000.0,
                    (captureWork - stats.captureWorkStart) / (fmax(1.0, captured - stats.captureStart) * 1000000.0),
                    (publishWait - stats.publishWaitStart) / (fmax(1.0, captured - stats.captureStart) * 1000000.0),
                    stats.windowDefer / (stats.windowFrames * 1000000.0),
                    stats.windowSendLock / (stats.windowFrames * 1000000.0));
                const double frameMs = stats.windowFrames * 1000000.0;
                const unsigned pointers = __atomic_load_n(&client->h264RemotePointer,__ATOMIC_RELAXED);
                const bool held = __atomic_load_n(&client->remoteHeld,__ATOMIC_RELAXED) != 0;
                const uint32_t token = __atomic_load_n(&client->sourceToken,__ATOMIC_RELAXED);
                const bool remote = held || client->sampleHeld || pointers != client->samplePointer;
                const TVOrigin origin = tvSourceOf(client->previousSourceToken,token,remote);
                const bool unidentified = origin == TVRemote && !window.sourceTagged;
                const char *name = unidentified ? "RFB_REMOTE" : tvSourceName(origin);
                TV139_REPORT("V10.43 RFB50 client=%s phase=input frame=%llu source=%s run=%u pointerSample=%u pointerTotal=%u downTotal=%u handlerTotalMs=%.2f recoveryGood=%u recoverySlow=%u sendFPS=%.1f maxWriteMs=%.2f | %s",
                    client->clientId8, (unsigned long long)frame,name,token>>1,
                    pointers-client->samplePointer,pointers,
                    __atomic_load_n(&client->h264RemoteDown, __ATOMIC_RELAXED),
                    __atomic_load_n(&client->h264InputWorkNs, __ATOMIC_RELAXED) / 1000000.0,
                    stats.rate.goodFrames, stats.rate.slowFrames, stats.windowFrames / seconds,
                    stats.windowMaxWrite / 1000000.0, unidentified ? "Điều khiển RFB" : tvSourceTitle(origin));
                client->samplePointer = pointers;
                client->sampleHeld = held;
                client->previousSourceToken = token;
                TV139_REPORT("V10.43 RFB50 client=%s phase=timing frame=%llu copyMs=%.2f vtMs=%.2f annexBMs=%.2f assembleMs=%.2f requestSamples=%u maxRequestToEncodeMs=%.2f maxSendToNextRequestMs=%.2f maxAU=%zu idrCount=%u deferredKeyFrames=%u",
                    client->clientId8, (unsigned long long)frame, stats.windowCopy / frameMs,
                    stats.windowVT / frameMs, stats.windowPack / frameMs, stats.windowAssemble / frameMs,
                    stats.windowRequests, stats.windowRequestMax / 1000000.0,
                    stats.windowReturnMax / 1000000.0, stats.windowLargestAU, stats.windowIDRs, stats.windowPostponed);
                const double samplesMs = fmax(1.0, captured - stats.captureStart) * 1000000.0;
                TV139_REPORT("V10.43 RFB50 client=%s phase=capture frame=%llu renderMs=%.2f transferMs=%.2f wrapMs=%.2f unchanged=%llu adaptive=%d targetBps=%u selectedBps=%u fullPct=%.1f sustained=%d",
                    client->clientId8, (unsigned long long)frame, (render - stats.renderStart) / samplesMs,
                    (transfer - stats.transferStart) / samplesMs, (wrap - stats.wrapStart) / samplesMs,
                    (unsigned long long)(unchanged - stats.unchangedStart),
                    (int)tv117Enabled(client, tagged), stats.rate.bps, gH264TargetBps,
                    100.0 * stats.windowFull / stats.windowFrames, (int)sustained);
                TV139_REPORT("V10.43 RFB50 client=%s phase=work frame=%llu sourceMs=%.2f scaleOrCopyMs=%.2f fastScaleFrames=%llu boxFrames=%llu encodeFPS=%.1f maxWriteMs=%.2f largeAU=%u maxIDR=%zu maxReturnFrame=%llu",
                    client->clientId8, (unsigned long long)frame, (source - stats.sourceStart) / samplesMs,
                    (scale - stats.scaleStart) / samplesMs, (unsigned long long)(fast - stats.fastStart),
                    (unsigned long long)(box - stats.boxStart),
                    (stats.frames - stats.encodeStartCount) / seconds, stats.windowMaxWrite / 1000000.0,
                    stats.windowLarge, stats.windowLargestIDR, (unsigned long long)stats.windowReturnFrame);
                TV139_REPORT("V10.43 RFB50 client=%s phase=native frame=%llu requested=%d appleLL=%d directFrames=%u samples=%u encodeP95Ms=%u overflowMs=251 fallback=%d thermal=%ld appleFramesTotal=%u dropTotal=%u retryOKTotal=%u toBTotal=%u cooldown=%u strikes=%u",
                    client->clientId8,(unsigned long long)frame,gNativeMode,(int)stats.appleLL,
                    stats.encodeTimes.direct,stats.encodeTimes.count,tv123P95(stats.encodeTimes),
                    (int)(client->h264DirectFailed || blocked),(long)[NSProcessInfo processInfo].thermalState,
                    apple.sent,apple.drops,apple.recovered,apple.switches,apple.cooldown,apple.strikes);
                stats.encodeTimes = {};
                TV139_REPORT("V10.43 RFB50 client=%s phase=path frame=%llu metalEnabled=%d metalTotal=%llu smallRotateTotal=%llu directEncodeTotal=%llu",
                    client->clientId8,(unsigned long long)frame,(int)gH264MetalHalf,
                    (unsigned long long)gMetalFrames.load(),(unsigned long long)gSmallRotations.load(),
                    (unsigned long long)gMetalEncoded.load());
                TV139_REPORT("V10.43 RFB50 client=%s phase=publish frame=%llu publishFPS=%.1f delayed=%llu coalesced=%llu requestsDuringWrite=%llu windowTotal=%llu queuedNextTotal=%llu",
                    client->clientId8, (unsigned long long)frame, (published - stats.publishStart) / seconds,
                    (unsigned long long)(delayed - stats.delayedStart), (unsigned long long)(replaced - stats.replacedStart),
                    (unsigned long long)stats.windowEarly, (unsigned long long)client->h264TaggedTotal,
                    (unsigned long long)client->h264CarriedTotal);
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
                struct tcp_connection_info tcp = {};
                socklen_t tcpSize = sizeof(tcp);
                if (getsockopt(cl->sock, IPPROTO_TCP, TCP_CONNECTION_INFO, &tcp, &tcpSize) == 0 &&
                    tcpSize >= offsetof(struct tcp_connection_info,tcpi_txretransmitbytes)+sizeof(tcp.tcpi_txretransmitbytes) &&
                    tcpSize >= offsetof(struct tcp_connection_info,tcpi_snd_sbbytes)+sizeof(tcp.tcpi_snd_sbbytes)) {
                    const uint64_t total = tcp.tcpi_txretransmitbytes;
                    const long long delta = stats.txValid && total >= stats.txTotal ?
                        (long long)(total - stats.txTotal) : -1;
                    stats.txValid = true;
                    stats.txTotal = total;
                    TV139_REPORT("V10.43 RFB50 client=%s phase=tcp frame=%llu rttMs=%u smoothedMs=%u retransmitBytesTotal=%llu tcpQueueBytes=%u retransmitDelta=%lld updateBytes=%zu",
                        client->clientId8, (unsigned long long)frame, (unsigned)tcp.tcpi_rttcur, (unsigned)tcp.tcpi_srtt,
                        (unsigned long long)total,(unsigned)tcp.tcpi_snd_sbbytes,delta,update.length);
                }
#endif
                TV139_REPORT("V10.43 RFB50 client=%s phase=cadence frame=%llu tickFPS=%.1f ticksOver25=%llu wakes=%llu pendingMaxMs=%.2f publishToEncodeMaxMs=%.2f capToWireMaxMs=%.2f ageOver33=%u encodeOverBudget=%u ackWaitGe80=%u inlineVT=%u",
                    client->clientId8,(unsigned long long)frame,(ticks-stats.ticksStart)/seconds,
                    (unsigned long long)(late-stats.lateStart),(unsigned long long)(wakes-stats.wakeStart),
                    stats.windowMaxPublish/1e6,stats.windowMaxQueue/1e6,stats.windowMaxAge/1e6,
                    stats.windowOld,stats.windowOver,stats.windowBlocked,stats.windowInline);
                stats.ticksStart = ticks;
                stats.lateStart = late;
                stats.wakeStart = wakes;
                stats.windowMaxAge = stats.windowMaxQueue = stats.windowMaxPublish = 0;
                stats.windowInline = stats.windowOld = stats.windowBlocked = stats.windowOver = 0;
                stats.publishStart = published;
                stats.delayedStart = delayed;
                stats.replacedStart = replaced;
                stats.windowEarly = 0;
                stats.sourceStart = source;
                stats.renderStart = render;
                stats.transferStart = transfer;
                stats.wrapStart = wrap;
                stats.unchangedStart = unchanged;
                stats.scaleStart = scale;
                stats.fastStart = fast;
                stats.boxStart = box;
                stats.encodeStartCount = stats.frames;
                stats.windowReturnFrame = stats.windowMaxWrite = 0;
                stats.windowLarge = stats.windowPostponed = 0;
                stats.windowLargestIDR = 0;
                stats.windowCopy = stats.windowVT = stats.windowPack = stats.windowAssemble = 0;
                stats.windowRequestMax = stats.windowReturnMax = 0;
                stats.windowLargestAU = stats.windowRequests = stats.windowIDRs = 0;
                stats.windowStart = now;
                stats.captureStart = captured;
                stats.captureWorkStart = captureWork;
                stats.publishWaitStart = publishWait;
                stats.windowDefer = stats.windowSendLock = 0;
                stats.windowFrames = stats.windowBytes = stats.windowEncode = stats.windowWrite = stats.windowFull = 0;
                client->h264LongestSendGapNs = 0;
            }
        }
        tv117AfterWrite(client, tagged, sustained, frame, payloadBytes, now, now - beforeWrite, waitNs);
        return 1;
    }
}
#endif

#if DEBUG
static uint64_t threadCpuTimeNs(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) {
        perror("clock_gettime(CLOCK_THREAD_CPUTIME_ID)");
        abort();
    }
    return (uint64_t)ts.tv_sec * NSEC_PER_SEC + (uint64_t)ts.tv_nsec;
}

// These hooks bracket encoding AND synchronous socket writes, not just encoding.
static void displayHook(rfbClientPtr cl) {
    TVClientState *st = tvGetClientState(cl);
    if (!st)
        return;
    st->updateStartBytes = (uint32_t)rfbStatGetSentBytes(cl);
    st->updateStartNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    st->updateStartCpuNs = threadCpuTimeNs();
    if (!st->statsStartNs)
        st->statsStartNs = st->updateStartNs;
}

static void displayFinishedHook(rfbClientPtr cl, int result) {
    TVClientState *st = tvGetClientState(cl);
    if (!st)
        return;
    uint64_t cpuNs = threadCpuTimeNs();
    uint64_t nowNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    st->updateWallNs += nowNs - st->updateStartNs;
    st->updateCpuNs += cpuNs - st->updateStartCpuNs;
    st->updateBytes += (uint32_t)((uint32_t)rfbStatGetSentBytes(cl) - st->updateStartBytes);
    st->updateCount++;
    double seconds = (double)(nowNs - st->statsStartNs) / NSEC_PER_SEC;
    if (seconds >= 5.0 || !result) {
        TVLog(@"update stats client=%s encoding=%d updates=%u rate=%.2f/s wall=%.2fms cpu=%.2fms "
               @"rfb=%.2fMbps result=%d",
              st->clientId8, cl->preferredEncoding, st->updateCount, st->updateCount / seconds,
              (double)st->updateWallNs / NSEC_PER_MSEC / st->updateCount,
              (double)st->updateCpuNs / NSEC_PER_MSEC / st->updateCount,
              (double)st->updateBytes * 8.0 / seconds / 1e6, result);
        st->statsStartNs = nowNs;
        st->updateWallNs = st->updateCpuNs = st->updateBytes = 0;
        st->updateCount = 0;
    }
}
#endif

static dispatch_queue_t gWheelQueue = nil; // serial queue for wheel gestures

static void wheelScheduleFlush(rfbClientPtr cl, CGPoint anchorPoint, double delaySec, int rotQ) {
    TVClientState *st = tvGetClientState(cl);
    if (!st)
        return;

    if (gWheelStepPx <= 0) { // disabled
        st->wheelAccumPx = 0.0;
        st->wheelFlushScheduled = NO;
        return;
    }

    // Ensure client remains valid during delayed execution
    rfbIncrClientRef(cl);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delaySec * NSEC_PER_SEC)), gWheelQueue, ^{
        TVClientState *st2 = tvGetClientState(cl);
        if (!st2) {
            rfbDecrClientRef(cl);
            return;
        }

        // Consume the entire accumulation in one gesture to avoid many small drags.
        double takeRaw = st2->wheelAccumPx;
        st2->wheelAccumPx = 0.0; // zero out
        st2->wheelFlushScheduled = NO;
        double mag = fabs(takeRaw);
        if (mag < 1.0) {
            rfbDecrClientRef(cl);
            return;
        }

        // Velocity-like amplification: for larger accumulations (faster wheel),
        // slightly increase distance instead of emitting many short drags.
        double amp = 1.0 + fmin(gWheelAmpCap, gWheelAmpCoeff * log1p(mag / fmax(gWheelStepPx, 1.0)));
        double take = copysign(mag * amp, takeRaw);

        // Guarantee a small-but-meaningful movement for tiny scrolls
        if (fabs(take) < (gWheelMinTakeRatio * gWheelStepPx)) {
            take = copysign(gWheelMinTakeRatio * gWheelStepPx, take);
        }

        // Absolute clamp for safety
        double absClamp = gWheelMaxStepPx * gWheelAbsClampFactor;
        if (take > absClamp)
            take = absClamp;
        if (take < -absClamp)
            take = -absClamp;

        // Map VNC-vertical delta into device axis based on rotation
        CGFloat dx = 0, dy = 0;
        switch (rotQ & 3) {
        case 0: // portrait
            dx = 0;
            dy = (CGFloat)take;
            break;
        case 2: // upside-down
            dx = 0;
            dy = (CGFloat)(-take);
            break;
        case 1: // landscape left (90 CW)
            dx = (CGFloat)(+take);
            dy = 0;
            break;
        case 3: // landscape right (270 CW)
            dx = (CGFloat)(-take);
            dy = 0;
            break;
        }

        CGFloat endX = anchorPoint.x + dx;
        CGFloat endY = anchorPoint.y + dy;
        if (endX < 0)
            endX = 0;
        CGFloat maxX = (CGFloat)gSrcWidth - 1;
        if (endX > maxX)
            endX = maxX;
        if (endY < 0)
            endY = 0;
        CGFloat maxY = (CGFloat)gSrcHeight - 1;
        if (endY > maxY)
            endY = maxY;
        CGPoint endPt = CGPointMake(endX, endY);

        // Duration scales sub-linearly with distance; parameters configurable
        double dur = gWheelDurBase + gWheelDurK * sqrt(fabs(take));
        if (dur > gWheelDurMax)
            dur = gWheelDurMax;
        if (dur < gWheelDurMin)
            dur = gWheelDurMin;

        [[STHIDEventGenerator sharedGenerator] dragLinearWithStartPoint:anchorPoint endPoint:endPt duration:dur];

        rfbDecrClientRef(cl);
    });
}

static void ptrAddEvent(int buttonMask, int x, int y, rfbClientPtr cl) {
    if (gViewOnly)
        return;

    STHIDEventGenerator *gen = [STHIDEventGenerator sharedGenerator];
#if defined(TV106_RFB_H264)
    @synchronized(gen) { if (tvmtOwner) return; }
#endif
    CGPoint pt = vncPointToDevicePoint(x, y);

    TVClientState *st = tvGetClientState(cl);
    int lastMask = st ? st->lastButtonMask : 0;
#if defined(TV106_RFB_H264)
    const uint64_t inputStarted = tv115Now();
#endif

    // Left button (bit 0)
    bool leftNow = (buttonMask & 1) != 0;
    bool leftPrev = (lastMask & 1) != 0;
    if (leftNow && !leftPrev) {
        [gen touchDownAtPoints:&pt touchCount:1];
    } else if (!leftNow && leftPrev) {
        [gen liftUpAtPoints:&pt touchCount:1];
    } else if (leftNow) {
        CGPoint p = pt;
        [gen _updateTouchPoints:&p count:1];
    }

    // Middle button (bit 1 -> mask 2): map to Power key
    bool midNow = (buttonMask & 2) != 0;
    bool midPrev = (lastMask & 2) != 0;
    if (midNow && !midPrev) {
        [gen powerDown];
    } else if (!midNow && midPrev) {
        [gen powerUp];
    }

    // Right button (bit 2 -> mask 4): map to Home/Menu key
    bool rightNow = (buttonMask & 4) != 0;
    bool rightPrev = (lastMask & 4) != 0;
    if (rightNow && !rightPrev) {
        [gen menuDown];
    } else if (!rightNow && rightPrev) {
        [gen menuUp];
    }

    // Wheel emulation: coalesce ticks and perform async flicks off the VNC thread.
    bool wheelUpNow = (buttonMask & 8) != 0;  // button 4
    bool wheelDnNow = (buttonMask & 16) != 0; // button 5
    bool wheelUpPrev = (lastMask & 8) != 0;
    bool wheelDnPrev = (lastMask & 16) != 0;

    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        gWheelQueue = dispatch_queue_create("com.82flex.trollvnc.wheel", DISPATCH_QUEUE_SERIAL_WITH_AUTORELEASE_POOL);
    });

    if (gWheelStepPx > 0 && ((wheelUpNow && !wheelUpPrev) || (wheelDnNow && !wheelDnPrev))) {
        double delta = (wheelDnNow && !wheelDnPrev) ? +gWheelStepPx : -gWheelStepPx;
        if (gWheelNaturalDir)
            delta = -delta;
        int rotQ = (gOrientationSyncEnabled ? gRotationQuad.load(std::memory_order_relaxed) : 0) & 3;
        // Ensure client remains valid while we touch its state asynchronously
        rfbIncrClientRef(cl);
        dispatch_async(gWheelQueue, ^{
            TVClientState *st2 = tvGetClientState(cl);
            if (st2) {
                st2->wheelAccumPx += delta;
                if (!st2->wheelFlushScheduled) {
                    st2->wheelFlushScheduled = YES;
                    wheelScheduleFlush(cl, pt, gWheelCoalesceSec, rotQ);
                }
            }
            rfbDecrClientRef(cl);
        });
    }

    if (st)
        st->lastButtonMask = buttonMask;
#if defined(TV106_RFB_H264)
    if (st) {
        const uint64_t work = tv115Now() - inputStarted;
        __atomic_fetch_add(&st->h264InputWorkNs,work,__ATOMIC_RELAXED);
        __atomic_store_n(&st->remoteHeld,(unsigned)leftNow,__ATOMIC_RELAXED);
        if (leftNow && !leftPrev) {
            st->h264DownNs = inputStarted;
            __atomic_fetch_add(&st->h264RemoteDown, 1u, __ATOMIC_RELAXED);
        }
        __atomic_fetch_add(&st->h264RemotePointer, 1u, __ATOMIC_RELAXED);
        if (leftNow != leftPrev && __atomic_load_n(&st->h264Window.sourceOffered,__ATOMIC_RELAXED)) {
            TVLog(@"V10.43 RFB50 client=%s phase=gesture source=A14_REMOTE event=%s gesture=%u frame=%llu handlerMs=%.3f handlerSpanMs=%.3f | A14 điều khiển",
                st->clientId8,leftNow?"down":"up",__atomic_load_n(&st->h264RemoteDown,__ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&st->h264Sent,__ATOMIC_RELAXED),work / 1000000.0,
                !leftNow && st->h264DownNs && inputStarted >= st->h264DownNs
                    ? (inputStarted - st->h264DownNs) / 1000000.0 : 0.0);
        }
    }
#endif
}

#pragma mark - Bonjour (mDNS) Advertisement

static NSNetService *gBonjourService = nil;     // VNC service (_rfb._tcp.)
static NSNetService *gBonjourHttpService = nil; // Optional HTTP service (_http._tcp.)

// Compute a short, per-boot stable hash suffix (8 hex chars) from boot time
static NSString *tvBootHash8(void) {
    static NSString *suf = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        // Read boot time from the kernel (stable across process restarts in the same boot)
        struct timeval boottv = {0};
        size_t len = sizeof(boottv);
        int mib[2] = {CTL_KERN, KERN_BOOTTIME};
        int rc = sysctl(mib, 2, &boottv, &len, NULL, 0);

        uint64_t h = 1469598103934665603ULL; // FNV-1a 64-bit offset basis
        const uint64_t p = 1099511628211ULL; // prime
        if (rc == 0 && len == sizeof(boottv)) {
            uint64_t sec = (uint64_t)boottv.tv_sec;
            uint64_t usec = (uint64_t)boottv.tv_usec;
            for (int i = 0; i < 8; i++) {
                h ^= (uint8_t)((sec >> (i * 8)) & 0xFF);
                h *= p;
            }
            for (int i = 0; i < 8; i++) {
                h ^= (uint8_t)((usec >> (i * 8)) & 0xFF);
                h *= p;
            }
        } else {
            // Fallback: hash the monotonic uptime seconds (may vary between app restarts in same boot)
            uint64_t up_ms = (uint64_t)([NSProcessInfo processInfo].systemUptime * 1000.0);
            for (int i = 0; i < 8; i++) {
                h ^= (uint8_t)((up_ms >> (i * 8)) & 0xFF);
                h *= p;
            }
        }
        unsigned int shortHash = (unsigned int)(h & 0xFFFFFFFFu); // 32-bit
        suf = [NSString stringWithFormat:@"%08x", shortHash];
    });
    return suf;
}

// Compose Bonjour service name as gDesktopName + 8-char boot hash, clamped to 63 bytes
static NSString *tvBonjourServiceName(NSString *baseName) {
    NSString *name = baseName ?: @"TrollVNC";
    NSString *suffix = tvBootHash8();
    // mDNS single-label length limit is 63 bytes (UTF-8). We reserve suffix bytes.
    const NSUInteger maxBytes = 63;
    NSData *data = [name dataUsingEncoding:NSUTF8StringEncoding];
    // Reserve bytes for "-" + 8-char suffix (ASCII)
    NSUInteger reserve = suffix.length + 1; // hyphen + suffix
    if (reserve >= maxBytes) {
        // Pathological, but keep at least the suffix
        return suffix;
    }
    while (data.length + reserve > maxBytes && name.length > 0) {
        name = [name substringToIndex:name.length - 1];
        data = [name dataUsingEncoding:NSUTF8StringEncoding];
    }
    if (name.length == 0) {
        return suffix; // no space left for hyphen
    }
    return [NSString stringWithFormat:@"%@-%@", name, suffix];
}

@interface TVBonjourDelegate : NSObject <NSNetServiceDelegate>
@end

@implementation TVBonjourDelegate
- (void)netServiceDidPublish:(NSNetService *)sender {
    TVLog(@"Bonjour: published %@.%@:%ld", sender.name, sender.type, (long)sender.port);
}
- (void)netService:(NSNetService *)sender didNotPublish:(NSDictionary<NSString *, NSNumber *> *)errorDict {
    TVLog(@"Bonjour: failed to publish %@.%@ (err=%@)", sender.name, sender.type, errorDict);
}
- (void)netServiceDidStop:(NSNetService *)sender {
    TVLog(@"Bonjour: stopped %@.%@", sender.name, sender.type);
}
@end

static TVBonjourDelegate *gBonjourDelegate = nil;

static NSData *bonjourTXTRecord(void) {
    // Minimal helpful metadata for clients
    // Keys kept short; values ASCII per convention
    NSMutableDictionary<NSString *, NSData *> *txt = [NSMutableDictionary dictionary];
    // Name
    if (gDesktopName.length > 0) {
        txt[@"vn"] = [gDesktopName dataUsingEncoding:NSUTF8StringEncoding];
    }
    // View-only flag
    txt[@"vo"] = [[NSString stringWithFormat:@"%d", gViewOnly ? 1 : 0] dataUsingEncoding:NSASCIIStringEncoding];
    // HTTP availability
    txt[@"hp"] = [[NSString stringWithFormat:@"%d", gHttpPort] dataUsingEncoding:NSASCIIStringEncoding];
    // FPS pref (if provided)
    if (gFpsMin || gFpsPref || gFpsMax) {
        NSString *fps = [NSString stringWithFormat:@"%d:%d:%d", gFpsMin, gFpsPref, gFpsMax];
        txt[@"fps"] = [fps dataUsingEncoding:NSASCIIStringEncoding];
    }
    return [NSNetService dataFromTXTRecordDictionary:txt];
}

static void refreshBonjourTXTRecord(void) {
    if (![NSThread isMainThread]) {
        dispatch_async(dispatch_get_main_queue(), ^{
            refreshBonjourTXTRecord();
        });
        return;
    }
    if (!gBonjourService)
        return;
    [gBonjourService setTXTRecordData:bonjourTXTRecord()];
}

static void stopBonjour(void) {
    // NSNetService expects interactions on a runloop thread (prefer main).
    if (![NSThread isMainThread]) {
        dispatch_sync(dispatch_get_main_queue(), ^{
            stopBonjour();
        });
        return;
    }
    if (gBonjourService) {
        [gBonjourService stop];
        gBonjourService = nil;
    }
    if (gBonjourHttpService) {
        [gBonjourHttpService stop];
        gBonjourHttpService = nil;
    }
}

static void startBonjour(void) {
    // NSNetService expects interactions on a runloop thread (prefer main).
    if (![NSThread isMainThread]) {
        dispatch_async(dispatch_get_main_queue(), ^{
            startBonjour();
        });
        return;
    }
    if (!gBonjourEnabled) {
        TVLog(@"Bonjour: disabled");
        return;
    }

    if (!gBonjourDelegate)
        gBonjourDelegate = [TVBonjourDelegate new];

    // Publish VNC service: _rfb._tcp. on gPort
    if (!gBonjourService) {
        NSString *svcName = tvBonjourServiceName(gDesktopName);
        gBonjourService = [[NSNetService alloc] initWithDomain:@"local." type:@"_rfb._tcp." name:svcName port:gPort];
        gBonjourService.delegate = gBonjourDelegate;
        [gBonjourService setTXTRecordData:bonjourTXTRecord()];
        [gBonjourService publish];
    } else {
        [gBonjourService stop];
        gBonjourService = nil;
        startBonjour();
        return;
    }

    // Optionally publish HTTP service when enabled
    if (gHttpPort > 0) {
        if (gBonjourHttpService) {
            [gBonjourHttpService stop];
            gBonjourHttpService = nil;
        }
        NSString *svcName = tvBonjourServiceName(gDesktopName);
        gBonjourHttpService = [[NSNetService alloc] initWithDomain:@"local."
                                                              type:@"_http._tcp."
                                                              name:svcName
                                                              port:gHttpPort];
        gBonjourHttpService.delegate = gBonjourDelegate;
        [gBonjourHttpService publish];
    }
}

#pragma mark - Control Socket

static int gTvCtlListenFd = -1;
static dispatch_source_t gTvCtlAcceptSource = NULL;

// Number of connected clients
static int gClientCount = 0;

// Subscribers for control change notifications (store as NSNumber wrapping fd)
static NSMutableSet<NSNumber *> *gTvCtlSubscribers = nil;
static dispatch_source_t gTvCtlDebounceTimer = NULL; // debounce timer for change notifications

// Global client states, populated via newClientHook/clientGoneHook.
// Key: 8-char client id; Value: immutable snapshot dictionary.
static NSMutableDictionary<NSString *, NSDictionary<NSString *, id> *> *gClientStates = nil;

// Generate a stable-length 8-char id for a given socket fd (deterministic per fd).
static NSString *tvGenerateClientId8(int fd) {
    static uint64_t sSeed = 0;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        // Mix boot hash and time for seed
        NSString *boot = tvBonjourServiceName(@""); // 8-char suffix only when baseName is empty
        uint64_t h = 1469598103934665603ULL;
        for (NSUInteger i = 0; i < boot.length; i++) {
            unichar c = [boot characterAtIndex:i];
            h ^= (uint8_t)(c & 0xFF);
            h *= 1099511628211ULL;
        }
        struct timeval tv;
        gettimeofday(&tv, NULL);
        h ^= (uint64_t)tv.tv_sec;
        h *= 1099511628211ULL;
        h ^= (uint64_t)tv.tv_usec;
        h *= 1099511628211ULL;
        sSeed = h;
    });
    uint64_t x = sSeed ^ (uint64_t)(uint32_t)fd;
    // xorshift mix to spread bits
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    uint32_t v = (uint32_t)(x & 0xFFFFFFFFu);
    return [NSString stringWithFormat:@"%08x", v];
}

static int tvSetNonBlocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void tvStopControlSocket(void) {
    if (gTvCtlAcceptSource) {
        dispatch_source_cancel(gTvCtlAcceptSource);
        gTvCtlAcceptSource = NULL;
    }

    if (gTvCtlDebounceTimer) {
        dispatch_source_cancel(gTvCtlDebounceTimer);
        gTvCtlDebounceTimer = NULL;
    }

    // Close all subscriber sockets and clear set
    if (gTvCtlSubscribers) {
        @synchronized(gTvCtlSubscribers) {
            for (NSNumber *num in gTvCtlSubscribers) {
                int fd = [num intValue];
                if (fd >= 0)
                    close(fd);
            }
            [gTvCtlSubscribers removeAllObjects];
        }
    }

    if (gTvCtlListenFd >= 0) {
        close(gTvCtlListenFd);
        gTvCtlListenFd = -1;
    }
}

static void tvStartControlSocketIfNeeded(void) {
    if (!gTvCtlPort || isRepeaterEnabled())
        return;
    if (gTvCtlAcceptSource)
        return; // already started

    // Create listening socket bound to 127.0.0.1:gTvCtlPort
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        TVPrintError("Control socket: socket() failed: %s", strerror(errno));
        exit(EXIT_FAILURE);
    }

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)gTvCtlPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        TVPrintError("Control socket: bind 127.0.0.1:%d failed: %s", gTvCtlPort, strerror(errno));
        close(fd);
        exit(EXIT_FAILURE);
    }

    if (listen(fd, 8) < 0) {
        TVPrintError("Control socket: listen() failed: %s", strerror(errno));
        close(fd);
        exit(EXIT_FAILURE);
    }

    if (tvSetNonBlocking(fd) < 0) {
        TVPrintError("Control socket: failed to set O_NONBLOCK: %s", strerror(errno));
        // Continue anyway
    }

    gTvCtlListenFd = fd;

    static dispatch_queue_t sTVCtlQueue = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        sTVCtlQueue = dispatch_queue_create("com.82flex.trollvnc.control", DISPATCH_QUEUE_SERIAL_WITH_AUTORELEASE_POOL);
    });

    gTvCtlAcceptSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0, sTVCtlQueue);
    // Helper forward declaration
    void tvCtlHandleConnection(int cfd, struct sockaddr_in caddr);
    dispatch_source_set_event_handler(gTvCtlAcceptSource, ^{
        for (;;) {
            struct sockaddr_in caddr;
            socklen_t clen = sizeof(caddr);
            int cfd = accept(fd, (struct sockaddr *)&caddr, &clen);
            if (cfd < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    break;
                TVLog(@"Control socket: accept() error: %s", strerror(errno));
                break;
            }
#if defined(TV106_RFB_H264)
            // Keep the listener nonblocking, but use the per-connection timeouts below.
            int flags=fcntl(cfd, F_GETFL, 0);
            if (flags<0 || fcntl(cfd,F_SETFL,flags & ~O_NONBLOCK)<0) { close(cfd); continue; }
#endif
            tvCtlHandleConnection(cfd, caddr);
        }
    });

    dispatch_source_set_cancel_handler(gTvCtlAcceptSource, ^{
        if (gTvCtlListenFd >= 0) {
            close(gTvCtlListenFd);
            gTvCtlListenFd = -1;
        }
    });

    dispatch_resume(gTvCtlAcceptSource);
    TVLog(@"Control socket listening on 127.0.0.1:%d (daemon=%@, repeater=%@)", gTvCtlPort,
          gIsDaemonMode ? @"YES" : @"NO", isRepeaterEnabled() ? @"YES" : @"NO");
}

// ---------- Control Protocol Implementation ----------

static void tvCtlWriteAll(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t left = len;
    while (left > 0) {
        ssize_t n = send(fd, p, left, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        p += (size_t)n;
        left -= (size_t)n;
    }
}

// --- Subscription helpers ---
static void tvCtlAddSubscriber(int fd) {
    if (fd < 0)
        return;
    (void)tvSetNonBlocking(fd);
#ifdef SO_NOSIGPIPE
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    // Enable TCP keepalive to detect disappeared clients
    int kaOn = 1;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &kaOn, sizeof(kaOn));
#ifdef TCP_KEEPALIVE
    int kaIdle = 10;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, &kaIdle, sizeof(kaIdle));
#endif
#ifdef TCP_KEEPINTVL
    int kaIntvl = 3;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &kaIntvl, sizeof(kaIntvl));
#endif
#ifdef TCP_KEEPCNT
    int kaCnt = 3;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &kaCnt, sizeof(kaCnt));
#endif
    if (!gTvCtlSubscribers)
        gTvCtlSubscribers = [[NSMutableSet alloc] init];
    @synchronized(gTvCtlSubscribers) {
        [gTvCtlSubscribers addObject:@(fd)];
    }
    TVLog(@"Control socket: subscribed fd=%d (total=%lu)", fd, (unsigned long)gTvCtlSubscribers.count);
}

static void tvCtlRemoveSubscriber(int fd, BOOL closeFd) {
    if (!gTvCtlSubscribers)
        return;
    @synchronized(gTvCtlSubscribers) {
        [gTvCtlSubscribers removeObject:@(fd)];
    }
    if (closeFd && fd >= 0)
        close(fd);
    TVLog(@"Control socket: unsubscribed fd=%d", fd);
}

static void tvCtlBroadcastChanged(void) {
    if (!gTvCtlSubscribers || gTvCtlSubscribers.count == 0)
        return;
    const char *msg = "changed\n";
    size_t len = strlen(msg);
    NSMutableArray<NSNumber *> *dead = [NSMutableArray array];
    @synchronized(gTvCtlSubscribers) {
        for (NSNumber *num in gTvCtlSubscribers) {
            int fd = [num intValue];
            ssize_t n;
        retry_send:
            n = send(fd, msg, len, 0);
            if (n == (ssize_t)len)
                continue; // success
            if (n < 0) {
                if (errno == EINTR)
                    goto retry_send;
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    continue; // buffer temporarily full — skip, not dead
                // Truly dead (EPIPE, ECONNRESET, EBADF, etc.)
                [dead addObject:num];
            }
            // Partial write (0 <= n < len): best-effort for 8-byte msg, not fatal
        }
        if (dead.count) {
            for (NSNumber *num in dead) {
                int fd = [num intValue];
                (void)close(fd);
                [gTvCtlSubscribers removeObject:num];
            }
        }
    }
}

static void tvCtlScheduleBroadcastChanged(void) {
    // Coalesce rapid changes to ~150ms
    if (gTvCtlDebounceTimer) {
        dispatch_source_cancel(gTvCtlDebounceTimer);
        gTvCtlDebounceTimer = NULL;
    }

    dispatch_queue_t q = dispatch_get_main_queue();
    dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    gTvCtlDebounceTimer = t;

    uint64_t delayNs = (uint64_t)(150 * NSEC_PER_MSEC);
    dispatch_source_set_timer(t, dispatch_time(DISPATCH_TIME_NOW, delayNs), DISPATCH_TIME_FOREVER, delayNs / 4);
    dispatch_source_set_event_handler(t, ^{
        tvCtlBroadcastChanged();
        if (gTvCtlDebounceTimer) {
            dispatch_source_cancel(gTvCtlDebounceTimer);
            gTvCtlDebounceTimer = NULL;
        }
    });

    dispatch_resume(t);
}

static NSArray *tvSnapshotClients(void) {
    // Build JSON-safe snapshot
    NSMutableArray *arr = [NSMutableArray array];
    if (!gClientStates)
        return arr;

    NSDate *now = [NSDate date];
    // No dedicated lock object earlier; guard with @synchronized on dictionary itself.
    @synchronized(gClientStates) {
        [gClientStates enumerateKeysAndObjectsUsingBlock:^(NSString *key, NSDictionary *info, BOOL *stop) {
            (void)stop;
            NSString *cid = info[@"id"] ?: key;
            NSString *host = info[@"host"] ?: @"";
            NSNumber *viewOnly = info[@"viewOnly"] ?: @(NO);
            NSDate *connectAt = info[@"connectAt"];

            double t0 = connectAt ? [connectAt timeIntervalSince1970] : [now timeIntervalSince1970];
            double dur = [[NSNumber numberWithDouble:([now timeIntervalSince1970] - t0)] doubleValue];
            [arr addObject:@{
                @"id" : cid,
                @"host" : host,
                @"viewOnly" : viewOnly,
                @"connectedAt" : @(t0),
                @"durationSec" : @(dur)
            }];
        }];
    }

    return arr;
}

static NSData *tvCtlTSVForList(void) {
    NSArray *clients = tvSnapshotClients();
    NSMutableString *out = [NSMutableString string];

    // Header
    [out appendString:@"id\thost\tviewOnly\tconnectedAt\tdurationSec\n"];
    for (NSDictionary *c in clients) {
        NSString *cid = c[@"id"] ?: @"";
        NSString *host = c[@"host"] ?: @"";
        BOOL vo = [c[@"viewOnly"] boolValue];
        double t0 = [c[@"connectedAt"] doubleValue];
        double dur = [c[@"durationSec"] doubleValue];
        [out appendFormat:@"%@\t%@\t%@\t%.0f\t%.3f\n", cid, host, vo ? @"1" : @"0", t0, dur];
    }

    return [out dataUsingEncoding:NSUTF8StringEncoding];
}

static BOOL tvDisconnectClientById(NSString *cid, BOOL addToBlocklist) {
    if (!cid || cid.length == 0 || !gScreen)
        return NO;

    BOOL found = NO;
    rfbClientPtr cl = NULL;
    rfbClientIteratorPtr it = rfbGetClientIterator(gScreen);
    while ((cl = rfbClientIteratorNext(it))) {
        NSString *kid = tvGenerateClientId8(cl->sock);
        if (![kid isEqualToString:cid]) {
            continue;
        }

        found = YES;

        // Add to blocked hosts list if requested
        if (addToBlocklist) {
            do {
                NSString *host = (cl && cl->host) ? [NSString stringWithUTF8String:cl->host] : @"";
                if (!host.length) {
                    break;
                }

                if (!gBlockedHosts) {
                    gBlockedHosts = [[NSMutableSet alloc] init];
                }

                @synchronized(gBlockedHosts) {
                    [gBlockedHosts addObject:host];
                }

                TVLog(@"Blocked host: %@", host);
            } while (NO);
        }

        rfbCloseClient(cl);
        break;
    }

    rfbReleaseClientIterator(it);
    return found;
}

static NSData *tvCtlTextForKick(NSString *cid, BOOL addToBlocklist) {
    BOOL ok = tvDisconnectClientById(cid, addToBlocklist);
    const char *raw = ok ? "OK\n" : "NOT_FOUND\n";
    return [NSData dataWithBytes:raw length:strlen(raw)];
}

static BOOL tvDisconnectAllClients(void) {
    if (!gScreen)
        return NO;

    rfbClientPtr cl = NULL;
    rfbClientIteratorPtr it = rfbGetClientIterator(gScreen);
    while ((cl = rfbClientIteratorNext(it))) {
        rfbCloseClient(cl);
    }

    rfbReleaseClientIterator(it);
    return YES;
}

void tvCtlHandleConnection(int cfd, struct sockaddr_in caddr) {
    // Log peer and set short timeouts
    char ipbuf[INET_ADDRSTRLEN] = {0};
    const char *ip = inet_ntop(AF_INET, &caddr.sin_addr, ipbuf, sizeof(ipbuf));


    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    // Read a single line command
    uint8_t buf[1024];
    size_t off = 0;
    for (;;) {
        ssize_t n = recv(cfd, buf + off, sizeof(buf) - off, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        off += (size_t)n;
        if (off >= sizeof(buf))
            break;
        if (memchr(buf, '\n', off))
            break;
    }

    // Parse command
    NSString *cmd = [[NSString alloc] initWithBytes:buf length:off encoding:NSUTF8StringEncoding];
    if (!cmd)
        cmd = @"";
    cmd = [cmd stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];

    TVLog(@"Control socket: connection from %s:%d (fd=%d)", ip ? ip : "?", ntohs(caddr.sin_port), cfd);
    NSData *resp = nil;
    BOOL keepOpen = NO;
    if (cmd.length == 0) {
        resp = [@"ERR Empty\n" dataUsingEncoding:NSUTF8StringEncoding];
#ifdef THEBOOTSTRAP
    } else if ([cmd isEqualToString:@"apply-status"]) {
        // httpSock is an accepted client socket; use the HTTP listening sockets instead.
        BOOL vncListening = gScreen && (gScreen->listenSock >= 0 || gScreen->listen6Sock >= 0);
        BOOL httpListening = gScreen && (gScreen->httpListenSock >= 0 || gScreen->httpListen6Sock >= 0);
        BOOL ready = !gEnabled || (vncListening && (gHttpPort == 0 || httpListening));
        NSString *status = [NSString stringWithFormat:@"APPLY %@ %d %d %d %d %d\n",
                            gApplyGeneration ?: @"none", getpid(), (int)gEnabled, gPort, gHttpPort, (int)ready];
        resp = [status dataUsingEncoding:NSUTF8StringEncoding];
        TVLog(@"V7 Apply: status generation=%@ enabled=%d ready=%d port=%d http=%d vncListening=%d httpListening=%d",
              gApplyGeneration ?: @"none", (int)gEnabled, (int)ready, gPort, gHttpPort, (int)vncListening, (int)httpListening);
#endif
    } else if ([cmd isEqualToString:@"count"]) {
        NSString *s = [NSString stringWithFormat:@"%d\n", gClientCount];
        resp = [s dataUsingEncoding:NSUTF8StringEncoding];
    } else if ([cmd isEqualToString:@"list"]) {
        resp = tvCtlTSVForList();
    } else if ([cmd isEqualToString:@"subscribe on"]) {
        tvCtlAddSubscriber(cfd);
        const char *ok = "OK\n";
        resp = [NSData dataWithBytes:ok length:strlen(ok)];
        keepOpen = YES; // keep connection open for pushes
    } else if ([cmd isEqualToString:@"subscribe off"]) {
        tvCtlRemoveSubscriber(cfd, NO);
        const char *ok = "OK\n";
        resp = [NSData dataWithBytes:ok length:strlen(ok)];
    } else if ([cmd hasPrefix:@"disconnect "] || [cmd hasPrefix:@"kick "] || [cmd hasPrefix:@"block "]) {
        NSArray *parts = [cmd componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        NSString *cid = parts.count >= 2 ? parts[1] : @"";
        if ([cid isEqualToString:@"ALL"]) {
            tvDisconnectAllClients();
            resp = [@"OK\n" dataUsingEncoding:NSUTF8StringEncoding];
        } else if (cid.length != 8) {
            resp = [@"ERR InvalidID\n" dataUsingEncoding:NSUTF8StringEncoding];
        } else {
            BOOL shouldBlock = [cmd hasPrefix:@"block "];
            resp = tvCtlTextForKick(cid, shouldBlock);
        }
    } else {
        resp = [@"ERR Unknown\n" dataUsingEncoding:NSUTF8StringEncoding];
    }

    if (resp)
        tvCtlWriteAll(cfd, resp.bytes, resp.length);

    if (keepOpen) {
        // Do not close; subscriber lifecycle managed elsewhere
        return;
    }

    close(cfd);
}

#pragma mark - User Notifications

static void tvPublishUserSingleNotifs(void) {
    if (!gUserSingleNotifsEnabled || isRepeaterEnabled())
        return;

    BulletinManager *mgr = [BulletinManager sharedManager];

    if (gClientCount == 0) {
        dispatch_async(dispatch_get_main_queue(), ^(void) {
            [mgr revokeSingleNotification];
        });
        return;
    }

    NSDictionary *userInfo = @{
        @"clientCount" : @(gClientCount),
    };

    NSString *localizedContentTmpl;
    localizedContentTmpl = (gClientCount == 1) ? LocalizedString(@"There is %d active VNC client.", @"Localizable",
                                                                 tvLocalizationBundle(), @"trollvncserver")
                                               : LocalizedString(@"There are %d active VNC clients.", @"Localizable",
                                                                 tvLocalizationBundle(), @"trollvncserver");

    NSString *localizedContent = [NSString stringWithFormat:localizedContentTmpl, gClientCount];
    dispatch_async(dispatch_get_main_queue(), ^(void) {
        [mgr updateSingleBannerWithContent:localizedContent badgeCount:gClientCount userInfo:userInfo];
    });
}

static void tvPublishClientConnectedNotif(NSString *host) {
    if (!gUserClientNotifsEnabled || isRepeaterEnabled() || !host || host.length == 0)
        return;

    // Check if host is a loopback address
    if ([host isEqualToString:@"127.0.0.1"] || [host isEqualToString:@"::1"] || [host isEqualToString:@"localhost"] ||
        [host hasPrefix:@"127."] || [host hasPrefix:@"::ffff:127."]) {
        TVLog(@"Skipping notification for loopback connection from %@", host);
        return;
    }

    BulletinManager *mgr = [BulletinManager sharedManager];

    NSDictionary *userInfo = @{
        @"clientHost" : host,
    };

    NSString *localizedContentTmpl;
    localizedContentTmpl =
        LocalizedString(@"A VNC client connected from %@.", @"Localizable", tvLocalizationBundle(), @"trollvncserver");

    NSString *localizedContent = [NSString stringWithFormat:localizedContentTmpl, host];
    dispatch_async(dispatch_get_main_queue(), ^(void) {
        [mgr popBannerWithContent:localizedContent userInfo:userInfo];
    });
}

static void tvPublishClientDisconnectedNotif(NSString *host) {
    if (!gUserClientNotifsEnabled || !host || host.length == 0)
        return;

    BulletinManager *mgr = [BulletinManager sharedManager];

    NSDictionary *userInfo = @{
        @"clientHost" : host,
    };

    NSString *localizedContentTmpl;
    localizedContentTmpl = LocalizedString(@"A VNC client disconnected from %@.", @"Localizable",
                                           tvLocalizationBundle(), @"trollvncserver");

    NSString *localizedContent = [NSString stringWithFormat:localizedContentTmpl, host];
    dispatch_async(dispatch_get_main_queue(), ^(void) {
        [mgr popBannerWithContent:localizedContent userInfo:userInfo];
    });
}

#pragma mark - Client Handlers

static BOOL gIsCaptureStarted = NO;
static BOOL gIsClipboardStarted = NO;

#if !TARGET_OS_SIMULATOR
static BOOL gRestoreAssist = NO;
#endif

static void clientGoneHook(rfbClientPtr cl) {
    // Free per-client state
    TVClientState *st = tvGetClientState(cl);
    BOOL isRepeaterClient = NO;
    NSString *removeKey = nil;
    if (st) {
        isRepeaterClient = st->isRepeaterClient;
        if (st->clientId8[0] != '\0') {
            removeKey = [NSString stringWithUTF8String:st->clientId8];
        }
#if defined(TV106_RFB_H264)
        if (st->idle140.begin) {
            tv140Log(st);
            TVLog(@"V10.43 RFB50 client=%s phase=closed140 trials=%u sent=%u errors=%u renewals=%u attempts=%u tailSent=%u elapsedMs=%llu",
                  st->clientId8,st->idle140.trials,st->idle140.sent,st->idle140.errors,
                  st->idle140.renewals,st->idle140.attempts,st->idle140.tailSent,
                  (tv115Now()-st->idle140.begin)/1000000ULL);
            tv143Power(st->clientId8,false);
        }
        if (st->hand.mask) tvmtRelease(st);
        if (__atomic_load_n(&st->sourceToken,__ATOMIC_RELAXED)&1u) tv119OnMarker(cl,0);
        tv111SetH264Selected(cl, FALSE);
        tv136Report(st,true);
        if (st->h264Attempts)
            TVLog(@"V10.43 RFB50 client=%s phase=closed attempted=%llu sent=%llu lastPayload=%zu appleFramesTotal=%u dropTotal=%u retryOKTotal=%u toBTotal=%u",
                st->clientId8, (unsigned long long)st->h264Attempts, (unsigned long long)__atomic_load_n(&st->h264Sent,__ATOMIC_RELAXED),
                st->h264LastPayloadBytes,st->h264Apple.sent,st->h264Apple.drops,st->h264Apple.recovered,st->h264Apple.switches);
        tv106ResetEncoder(&st->h264);
#endif
        free(st);
        cl->clientData = NULL;
    }

    // Remove by cached id (fallback to fd-derived if unavailable)
    if (!removeKey)
        removeKey = tvGenerateClientId8(cl->sock);
    if (removeKey && gClientStates) {
        @synchronized(gClientStates) {
            [gClientStates removeObjectForKey:removeKey];
        }
    }

#if defined(TV106_RFB_H264)
    gViewerEpoch.fetch_add(1);
    gAttachedViewers.fetch_sub(1);
#endif
    // Decrement client count and stop capture if this was the last client.
    if (gClientCount > 0)
        gClientCount--;

    NSString *host = (cl && cl->host) ? [NSString stringWithUTF8String:cl->host] : @"";
    TVLog(@"Client %@ disconnected, active clients=%d", host, gClientCount);

    if (gIsCaptureStarted && gClientCount == 0) {
        [[ScreenCapturer sharedCapturer] endCapture];
        gIsCaptureStarted = NO;
        TVLog(@"No clients remaining; screen capture stopped.");
    }

    if (gIsClipboardStarted && gClientCount == 0) {
        [[ClipboardManager sharedManager] stop];
        gIsClipboardStarted = NO;
        TVLog(@"No clients remaining; clipboard listening stopped.");
    }

#if !TARGET_OS_SIMULATOR
    // AutoAssist: disable AssistiveTouch if we enabled it and no clients remain
    if (gClientCount == 0 && gRestoreAssist) {
        gRestoreAssist = NO;
        [PSAssistiveTouchSettingsDetail setEnabled:NO];
    }
#endif

    // KeepAlive: disable when no clients remain
    if (gClientCount == 0) {
        [[STHIDEventGenerator sharedGenerator] setKeepAliveInterval:0];
        TVLog(@"No clients remaining; KeepAlive stopped.");
    }

    // Update TXT with possibly changed state (e.g., viewOnly unaffected, but keep consistent)
    refreshBonjourTXTRecord();

    // Notify subscribers after removal (debounced)
    tvCtlScheduleBroadcastChanged();

    // Update user notification
    tvPublishUserSingleNotifs();

    // Notify client disconnected
    tvPublishClientDisconnectedNotif(host);

    // Stop the main run loop if this was a repeater client
    if (isRepeaterClient) {
        CFRunLoopStop(CFRunLoopGetMain());
    }
}

static enum rfbNewClientAction newClientHook(rfbClientPtr cl) {
    cl->clientGoneHook = clientGoneHook;
#if defined(TV106_RFB_H264)
    gViewerEpoch.fetch_add(1);
    gAttachedViewers.fetch_add(1);
    cl->clientFramebufferUpdateRequestHook = tv112UpdateRequested;
#endif
    if (!cl->viewOnly && gViewOnly)
        cl->viewOnly = TRUE;

    // Allocate per-client state bag
    TVClientState *st = (TVClientState *)calloc(1, sizeof(TVClientState));
    if (st) {
        st->lastButtonMask = 0;
        st->wheelAccumPx = 0;
        st->wheelFlushScheduled = NO;
        st->clientId8[0] = '\0';
        cl->clientData = st;
    }

    gClientCount++;
    TVLog(@"Client connected, active clients=%d", gClientCount);

    // Add to global client states
    NSString *clientId = tvGenerateClientId8(cl->sock);
    if (st && clientId.length) {
        // Cache into fixed buffer
        const char *u8 = [clientId UTF8String];
        if (u8) {
            size_t n = strnlen(u8, 8);
            memcpy(st->clientId8, u8, n);
            st->clientId8[n] = '\0';
        }
    }
    NSString *host = (cl && cl->host) ? [NSString stringWithUTF8String:cl->host] : @"";
    NSDate *now = [NSDate date];
    NSDictionary *entry = @{
        @"id" : clientId,
        @"host" : host,
        @"viewOnly" : @(cl->viewOnly ? YES : NO),
        @"connectAt" : now,
    };

    if (!gClientStates)
        gClientStates = [[NSMutableDictionary alloc] init];
    gClientStates[clientId] = entry;

    // Update TXT (e.g., potential dynamic flags in future)
    refreshBonjourTXTRecord();

    // Notify subscribers (debounced)
    tvCtlScheduleBroadcastChanged();

    // Update user notification
    tvPublishUserSingleNotifs();

    // Notify client connected
    tvPublishClientConnectedNotif(host);

    if (!gIsCaptureStarted && gClientCount > 0 && gFrameHandler) {
        // Start capture when entering non-zero client population.
        gIsCaptureStarted = YES;
        [[ScreenCapturer sharedCapturer] startCaptureWithFrameHandler:gFrameHandler];
        TVLog(@"Screen capture started (clients=%d).", gClientCount);
    }

    if (gClipboardEnabled && !gIsClipboardStarted && gClientCount > 0) {
        gIsClipboardStarted = YES;
        [[ClipboardManager sharedManager] start];
        TVLog(@"Clipboard listening started (clients=%d).", gClientCount);
    }

#if !TARGET_OS_SIMULATOR
    // AutoAssist: enable AssistiveTouch if not already enabled
    if (gClientCount > 0 && gAutoAssistEnabled && ![PSAssistiveTouchSettingsDetail isEnabled]) {
        gRestoreAssist = YES;
        [PSAssistiveTouchSettingsDetail setEnabled:YES];
    }
#endif

    // KeepAlive: enable when at least one client is connected and interval > 0
    if (gClientCount > 0 && gKeepAliveSec > 0.0) {
        [[STHIDEventGenerator sharedGenerator] setKeepAliveInterval:gKeepAliveSec];
        TVLog(@"KeepAlive started with interval (%.3f sec)", gKeepAliveSec);
    }

    return RFB_CLIENT_ACCEPT;
}

#pragma mark - Clipboard Extension

static std::atomic<int> gClipboardSuppressSend(0); // >0 means suppress sending clipboard to clients

static void setXCutTextLatin1(char *str, int len, rfbClientPtr cl) {
    (void)cl;
    if (!str || len < 0)
        len = 0;

    TVLog(@"Clipboard: received client cut text (Latin-1) len=%d", len);
    NSData *data = [NSData dataWithBytes:str length:(NSUInteger)len];
    NSString *s = [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
    if (!s)
        s = @"";

    dispatch_async(dispatch_get_main_queue(), ^{
        gClipboardSuppressSend.fetch_add(1, std::memory_order_relaxed);

        TVLog(@"Clipboard: applying client text to UIPasteboard (Latin-1), suppression now=%d",
              gClipboardSuppressSend.load(std::memory_order_relaxed));
        [[ClipboardManager sharedManager] setStringFromRemote:s];

        gClipboardSuppressSend.fetch_sub(1, std::memory_order_relaxed);
    });
}

static void setXCutTextUTF8(char *str, int len, rfbClientPtr cl) {
    (void)cl;
    if (!str || len < 0)
        len = 0;

    TVLog(@"Clipboard: received client cut text (UTF-8) len=%d", len);

    NSData *data = [NSData dataWithBytes:str length:(NSUInteger)len];
    NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (!s) {
        // Fallback try Latin-1 if UTF-8 decode fails
        s = [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
        if (!s)
            s = @"";
    }

    dispatch_async(dispatch_get_main_queue(), ^{
        gClipboardSuppressSend.fetch_add(1, std::memory_order_relaxed);

        TVLog(@"Clipboard: applying client text to UIPasteboard (UTF-8), suppression now=%d",
              gClipboardSuppressSend.load(std::memory_order_relaxed));
        [[ClipboardManager sharedManager] setStringFromRemote:s];

        gClipboardSuppressSend.fetch_sub(1, std::memory_order_relaxed);
    });
}

static void sendClipboardToClients(NSString *_Nullable text) {
    if (!gScreen) {
        TVLog(@"Clipboard: screen not initialized; skipping send");
        return;
    }

    if (!gClipboardEnabled) {
        TVLog(@"Clipboard: sync disabled; skipping send");
        return;
    }

    if (gClientCount <= 0) {
        TVLog(@"Clipboard: no connected clients; skipping send");
        return;
    }

    if (gClipboardSuppressSend.load(std::memory_order_relaxed) > 0) {
        TVLog(@"Clipboard: send suppressed (local set echo avoidance)");
        return; // suppressed (likely local set)
    }

    char *utf8 = NULL;
    int utf8Len = 0;
    char *latin1 = NULL;
    int latin1Len = 0;

    do {
        if (!text) {
            break;
        }

        // Prepare best-effort Latin-1 fallback
        NSData *latin1Data = [text dataUsingEncoding:NSISOLatin1StringEncoding allowLossyConversion:YES];
        latin1Len = (int)latin1Data.length;
        if (!latin1Len)
            break;

        latin1 = (char *)malloc((size_t)latin1Len);
        if (!latin1) {
            latin1Len = 0;
            break;
        }

        memcpy(latin1, [latin1Data bytes], (size_t)latin1Len);

    } while (0);

    do {
        if (!text) {
            break;
        }

        NSData *utf8Data = [text dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:NO];
        utf8Len = (int)utf8Data.length;
        if (!utf8Len)
            break;

        utf8 = (char *)malloc((size_t)utf8Len);
        if (!utf8) {
            utf8Len = 0;
            break;
        }

        memcpy(utf8, [utf8Data bytes], (size_t)utf8Len);

    } while (0);

    if (utf8 || latin1) {
        TVLog(@"Clipboard: sending to clients (utf8Len=%d, latin1Len=%d, clients=%d)", utf8Len, latin1Len,
              gClientCount);
    }

    if (utf8 && latin1) {
        rfbSendServerCutTextUTF8(gScreen, utf8, utf8Len, latin1, latin1Len);
    } else if (latin1) {
        rfbSendServerCutText(gScreen, latin1, latin1Len);
    } else {
        TVLog(@"Clipboard: no valid clipboard data to send");
    }

    if (utf8)
        free(utf8);

    if (latin1)
        free(latin1);
}

#pragma mark - Server-Side Cursor

NS_INLINE void setupXCursor(rfbScreenInfoPtr screen) {
    int width = 13, height = 11;

    const char cursor[] = "             "
                          " xx       xx "
                          "  xx     xx  "
                          "   xx   xx   "
                          "    xx xx    "
                          "     xxx     "
                          "    xx xx    "
                          "   xx   xx   "
                          "  xx     xx  "
                          " xx       xx "
                          "             ";
    const char mask[] = "xxxx     xxxx"
                        "xxxx     xxxx"
                        " xxxx   xxxx "
                        "  xxxx xxxx  "
                        "   xxxxxxx   "
                        "    xxxxx    "
                        "   xxxxxxx   "
                        "  xxxx xxxx  "
                        " xxxx   xxxx "
                        "xxxx     xxxx"
                        "xxxx     xxxx";

    rfbCursorPtr c = rfbMakeXCursor(width, height, (char *)cursor, (char *)mask);
    if (!c)
        return;

    c->xhot = width / 2;
    c->yhot = height / 2;
    rfbSetCursor(screen, c);
}

NS_INLINE void setupAlphaCursor(rfbScreenInfoPtr screen, int mode) {
    int i, j;
    rfbCursorPtr c = screen ? screen->cursor : NULL;
    if (!c)
        return;

    int maskStride = (c->width + 7) / 8;

    if (c->alphaSource) {
        free(c->alphaSource);
        c->alphaSource = NULL;
    }
    if (mode == 0)
        return;

    c->alphaSource = (unsigned char *)malloc((size_t)c->width * (size_t)c->height);
    if (!c->alphaSource)
        return;

    for (j = 0; j < c->height; j++) {
        for (i = 0; i < c->width; i++) {
            unsigned char value = (unsigned char)(0x100 * i / c->width);
            rfbBool masked = (c->mask[(i / 8) + maskStride * j] << (i & 7)) & 0x80;
            c->alphaSource[i + c->width * j] = (unsigned char)(masked ? (mode == 1 ? value : 0xff - value) : 0);
        }
    }

    if (c->cleanupMask)
        free(c->mask);

    c->mask = (unsigned char *)rfbMakeMaskFromAlphaSource(c->width, c->height, c->alphaSource);
    c->cleanupMask = TRUE;
}

#pragma mark - Setups (Native)

static void prepareClipboardManager(void) {
    // server->client sync; start/stop tied to client presence
    if (gClipboardEnabled) {
        [[ClipboardManager sharedManager] setOnChange:^(NSString *_Nullable text) {
            // If we’re in suppression (coming from client->server), do nothing
            if (gClipboardSuppressSend.load(std::memory_order_relaxed) > 0)
                return;
            sendClipboardToClients(text);
        }];
    } else {
        [[ClipboardManager sharedManager] setOnChange:nil];
    }
}

static void prepareScreenCapturer(void) {
    // Apply preferred frame rate (if provided)
    if (gFpsMin > 0 || gFpsPref > 0 || gFpsMax > 0) {
        TVLog(@"Applying preferred FPS to ScreenCapturer: min=%d pref=%d max=%d", gFpsMin, gFpsPref, gFpsMax);
        [[ScreenCapturer sharedCapturer] setPreferredFrameRateWithMin:gFpsMin preferred:gFpsPref max:gFpsMax];
    }

    gFrameHandler = ^(CMSampleBufferRef _Nonnull sampleBuffer) {
        handleFramebuffer(sampleBuffer);
    };
}

static void prepareBulletinManager(void) {
    BulletinManager *mgr = [BulletinManager sharedManager];
    [mgr revokeSingleNotification];
}

static void setupGeometry(void) {
    NSDictionary *props = [[ScreenCapturer sharedCapturer] renderProperties];
    gSrcWidth = [props[(__bridge NSString *)kIOSurfaceWidth] intValue];
    gSrcHeight = [props[(__bridge NSString *)kIOSurfaceHeight] intValue];
    if (gSrcWidth <= 0 || gSrcHeight <= 0) {
        TVPrintError("Failed to get screen dimensions");
        exit(EXIT_FAILURE);
    }

    // Apply output scaling if requested, then align (width multiple of 4)
    int tmpW = (gScale > 0.0 && gScale < 1.0) ? MAX(1, (int)floor((double)gSrcWidth * gScale)) : gSrcWidth;
    int tmpH = (gScale > 0.0 && gScale < 1.0) ? MAX(1, (int)floor((double)gSrcHeight * gScale)) : gSrcHeight;
    alignDimensions(tmpW, tmpH, &gWidth, &gHeight);
    gFBSize = (size_t)gWidth * (size_t)gHeight * (size_t)gBytesPerPixel;

    // Allocate double buffers (tightly packed BGRA/ARGB32)
    tvLabAllocate(&gFrontBuffer,&gBackBuffer,gWidth,gHeight,gFBSize);
    if (!gFrontBuffer || !gBackBuffer) {
        TVPrintError("Failed to allocate required frame buffers");
        exit(EXIT_FAILURE);
    }
}

#if !TARGET_IPHONE_SIMULATOR
// Rotate an orientation by N quadrants (each quadrant = 90° CW)
NS_INLINE UIInterfaceOrientation rotateOrientation(UIInterfaceOrientation o, int quads) {
    // Map orientation to quadrant index: Portrait=0, LandLeft=1, UpsideDown=2, LandRight=3
    int q;
    switch (o) {
    case UIInterfaceOrientationPortrait:
    default:
        q = 0;
        break;
    case UIInterfaceOrientationLandscapeLeft:
        q = 1;
        break;
    case UIInterfaceOrientationPortraitUpsideDown:
        q = 2;
        break;
    case UIInterfaceOrientationLandscapeRight:
        q = 3;
        break;
    }
    q = (q + quads) & 3;
    static const UIInterfaceOrientation map[] = {
        UIInterfaceOrientationPortrait,
        UIInterfaceOrientationLandscapeLeft,
        UIInterfaceOrientationPortraitUpsideDown,
        UIInterfaceOrientationLandscapeRight,
    };
    return map[q];
}
#endif

// Map UIInterfaceOrientation to rotation quadrant (clockwise degrees/90)
NS_INLINE int rotationForOrientation(UIInterfaceOrientation o) {
#if !TARGET_IPHONE_SIMULATOR
    if (gOrientationFixQuad != 0) {
        o = rotateOrientation(o, gOrientationFixQuad);
    }
#endif
    switch (o) {
    case UIInterfaceOrientationPortrait:
    default:
        return 0; // 0°
    case UIInterfaceOrientationPortraitUpsideDown:
        return 2; // 180°
    case UIInterfaceOrientationLandscapeLeft:
        return 1; // 90° CW
    case UIInterfaceOrientationLandscapeRight:
        return 3; // 270° CW
    }
}

static void setupOrientationObserver(void) {
    if (!gOrientationSyncEnabled)
        return;

    static FBSOrientationObserver *sObserver;
    sObserver = [[FBSOrientationObserver alloc] init];
    if (!sObserver) {
        TVPrintError("Failed to create orientation observer instance");
        exit(EXIT_FAILURE);
    }

    // Set update handler
    void (^handler)(FBSOrientationUpdate *) = ^(FBSOrientationUpdate *update) {
        if (!update)
            return;

        UIInterfaceOrientation activeOrientation = [update orientation];

        // Note: Actual framebuffer rotation will be handled in the next step.
        gRotationQuad.store(rotationForOrientation(activeOrientation), std::memory_order_relaxed);

#if DEBUG
        NSUInteger seq = [update sequenceNumber];
        NSInteger direction = [update rotationDirection];
        NSTimeInterval dur = [update duration];
        TVLog(@"Orientation update: seq=%lu dir=%ld ori=%ld dur=%.3f", seq, direction, (long)activeOrientation, dur);
#endif
    };

    [sObserver setHandler:handler];

    // Prime current orientation if available
    UIInterfaceOrientation activeOrientation = [sObserver activeInterfaceOrientation];
    gRotationQuad.store(rotationForOrientation(activeOrientation), std::memory_order_relaxed);

    TVLog(@"Orientation observer registered (initial=%ld -> rotQ=%d)", (long)activeOrientation,
          gRotationQuad.load(std::memory_order_relaxed));
}

#pragma mark - Setups (RFB)

static void setupRfbScreen(int argc, const char *argv[]) {
    int argcCopy = argc; // rfbGetScreen may modify argc/argv
    char **argvCopy = (char **)argv;
    int bitsPerSample = 8;
    gScreen = rfbGetScreen(&argcCopy, argvCopy, gWidth, gHeight, bitsPerSample, 3, gBytesPerPixel);
    if (!gScreen) {
        TVPrintError("Failed to create rfbScreenInfo with rfbGetScreen");
        exit(EXIT_FAILURE);
    }

    // BGRA (little-endian) layout
    gScreen->paddedWidthInBytes = gWidth * gBytesPerPixel;
    gScreen->serverFormat.redShift = bitsPerSample * 2;   // 16
    gScreen->serverFormat.greenShift = bitsPerSample * 1; // 8
    gScreen->serverFormat.blueShift = 0;
    gScreen->frameBuffer = (char *)gFrontBuffer;

    // Desktop name
#if defined(TV106_RFB_H264)
    // LibVNCServer truncates to 127 bytes including the feature tag.
    NSString *tagged = [gDesktopName stringByAppendingString:@" [TVMT1] [TVA2]"];
    if ([tagged lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 127)
        tagged = @"TrollVNC [TVMT1] [TVA2]";
    gScreen->desktopName = strdup(tagged.UTF8String);
#else
    gScreen->desktopName = strdup([gDesktopName UTF8String]);
#endif

    // Server ports
    gScreen->port = gPort;
    gScreen->ipv6port = gPort;

    // Server bind addresses
    in_addr_t v4Addr = INADDR_ANY;
    struct in6_addr v6Addr;
    memset(&v6Addr, 0, sizeof(v6Addr));

    TVBindHostKind hostKind = tvClassifyBindHost(gBindHost, &v4Addr, &v6Addr);
    if (hostKind == kTVBindHostKindIPv4) {
        gScreen->listenInterface = v4Addr;
    } else if (hostKind == kTVBindHostKindIPv6) {
        char ifaceBuf[INET6_ADDRSTRLEN];
        const char *iface = inet_ntop(AF_INET6, &v6Addr, ifaceBuf, sizeof(ifaceBuf));
        if (!iface) {
            TVPrintError("Failed to normalize IPv6 bind host");
            exit(EXIT_FAILURE);
        }
        gScreen->listen6Interface = strdup(iface);
    } else if (hostKind == kTVBindHostKindInvalid && gBindHost) {
        TVPrintError("Invalid host address: %s", [gBindHost UTF8String]);
        exit(EXIT_FAILURE);
    } else {
        // Do nothing; default ANY
    }

    // Event handlers
    gScreen->newClientHook = newClientHook;
#if DEBUG
    gScreen->displayHook = displayHook;
    gScreen->displayFinishedHook = displayFinishedHook;
#endif
    gScreen->setDesktopSizeHook = setDesktopSizeHook;
}

static void setupRfbEventHandlers(void) {
    gScreen->ptrAddEvent = ptrAddEvent;
    gScreen->kbdAddEvent = kbdAddEvent;
    gScreen->kbdReleaseAllKeys = kbdReleaseAllKeys;
}

static rfbBool tvCheckPasswordByList(rfbClientPtr cl, const char *passwd, int len) {
    // Check if client host is blocked
    if (gBlockedHosts && cl && cl->host) {
        NSString *host = [NSString stringWithUTF8String:cl->host];
        BOOL isBlocked = NO;
        @synchronized(gBlockedHosts) {
            isBlocked = [gBlockedHosts containsObject:host];
        }
        if (isBlocked) {
            TVLog(@"Rejected connection from blocked host: %@", host);
            return FALSE; // Reject authentication
        }
    }

    rfbBool rc = rfbCheckPasswordByList(cl, passwd, len);

    TVClientState *st = tvGetClientState(cl);
#if defined(TV106_RFB_H264)
    if (st) st->lanPasswordOK = rc != FALSE;
#endif
    NSString *updateKey = nil;
    if (st && st->clientId8[0] != '\0') {
        updateKey = [NSString stringWithUTF8String:st->clientId8];
    }

    if (!updateKey)
        updateKey = tvGenerateClientId8(cl->sock);
    if (updateKey && gClientStates) {
        @synchronized(gClientStates) {
            NSMutableDictionary *entry = [gClientStates[updateKey] mutableCopy];
            if (entry) {
                entry[@"viewOnly"] = @(cl->viewOnly ? YES : NO);
                gClientStates[updateKey] = [entry copy];
            }
        }
    }

    // Notify subscribers about property change (debounced)
    tvCtlScheduleBroadcastChanged();

    return rc;
}

static void setupRfbClassicAuthentication(void) {
    // Enable classic VNC authentication if environment variables are provided
    const char *envPwd = getenv("TROLLVNC_PASSWORD");
    const char *envViewPwd = getenv("TROLLVNC_VIEWONLY_PASSWORD");

    int fullCount = (envPwd && *envPwd) ? 1 : 0;
    int viewCount = (envViewPwd && *envViewPwd) ? 1 : 0;
    if (fullCount + viewCount > 0) {
        // Vector size = number of passwords + 1 for NULL terminator
        int vecCount = fullCount + viewCount + 1;
        gAuthPasswdVec = (char **)calloc((size_t)vecCount, sizeof(char *));

        int idx = 0;
        if (fullCount) {
            gAuthPasswdStr = strdup(envPwd);
            gAuthPasswdVec[idx++] = gAuthPasswdStr;
        }

        if (viewCount) {
            gAuthViewOnlyPasswdStr = strdup(envViewPwd);
            gAuthPasswdVec[idx++] = gAuthViewOnlyPasswdStr;
        }

        gAuthPasswdVec[idx] = NULL; // NULL-terminated array
        gScreen->authPasswdData = (void *)gAuthPasswdVec;

        // Index of first view-only password = number of full-access passwords
        // From that index onward (1-based in description, 0-based in array) are view-only.
        gScreen->authPasswdFirstViewOnly = fullCount;
        gScreen->passwordCheck = tvCheckPasswordByList;

        TVLog(@"Classic VNC authentication enabled via env: full=%d, view-only=%d", fullCount, viewCount);
    }
}

static void setupRfbCutTextHandlers(void) {
    // client->server sync
    if (gClipboardEnabled) {
        gScreen->setXCutText = setXCutTextLatin1;
        gScreen->setXCutTextUTF8 = setXCutTextUTF8;
        TVLog(@"Clipboard: client->server handlers registered (enabled)");
    } else {
        TVLog(@"Clipboard: client->server handlers not registered (disabled)");
    }
}

static void setupRfbServerSideCursor(void) {
    if (gCursorEnabled) {
        setupXCursor(gScreen);
        setupAlphaCursor(gScreen, 0);
        TVLog(@"Cursor: XCursor + alpha mode=2 enabled");
    } else {
        TVLog(@"Cursor: disabled (default; enable with -U on)");
    }
}

static void setupRfbHttpServer(void) {
    // Built-in HTTP server settings (see rfb.h http* fields)
    gScreen->httpEnableProxyConnect = TRUE; // always allow CONNECT if HTTP is enabled
    if (gHttpPort > 0) {
        gScreen->httpPort = gHttpPort; // enable HTTP on specified port
        gScreen->http6Port = gHttpPort;
        if (gHttpDirOverride) {
            // Use override absolute path
            gScreen->httpDir = strdup(gHttpDirOverride);
            TVLog(@"HTTP server config: port=%d, dir=%s (override), proxyConnect=YES", gHttpPort, gHttpDirOverride);
        } else {
            // Compute httpDir relative to executable: ../share/trollvnc/webclients
            do {
                NSString *exe = tvExecutablePath();
                NSString *exeDir = [exe stringByDeletingLastPathComponent];
                NSString *webRel;
#ifdef THEBOOTSTRAP
                webRel = @"./webclients";
#else
                webRel = @"../share/trollvnc/webclients";
#endif
                NSString *webPath = [[exeDir stringByAppendingPathComponent:webRel] stringByStandardizingPath];
                const char *fs = [webPath fileSystemRepresentation];
                if (fs && *fs) {
                    gScreen->httpDir = strdup(fs);
                    TVLog(@"HTTP server config: port=%d, dir=%@, proxyConnect=YES", gHttpPort, webPath);
                }
            } while (0);
        }
    } else {
        gScreen->httpPort = 0;   // disabled
        gScreen->httpDir = NULL; // do not set dir to avoid default startup
    }

    // SSL certificate and key (optional)
    if (gSslCertPath && *gSslCertPath) {
        gScreen->sslcertfile = strdup(gSslCertPath);
    }
    if (gSslKeyPath && *gSslKeyPath) {
        gScreen->sslkeyfile = strdup(gSslKeyPath);
    }
}

static BOOL gFileTransferRegistered = NO;

static void setupRfbFileTransferExtension(void) {
    if (!gFileTransferEnabled) {
        return;
    }

    TVLog(@"TightVNC 1.x file transfer extension registered");
    rfbRegisterTightVNCFileTransferExtension();

    gFileTransferRegistered = YES;
}

#pragma mark - Setups (Event Model)

static const long cSelectTimeout = 1e4; // 10 ms

// Background event thread for reverse-connection mode
static pthread_t gRfbEventThread = 0;
static std::atomic<int> gRfbEventThreadRunning(0);

static void *tvRfbEventThreadMain(void *arg) {
    (void)arg;
    for (;;) {
        if (!gRfbEventThreadRunning.load(std::memory_order_relaxed))
            break;
        if (!gScreen)
            break;
        rfbProcessEvents(gScreen, cSelectTimeout);
        if (!rfbIsActive(gScreen))
            break;
    }
    CFRunLoopStop(CFRunLoopGetMain());
    gRfbEventThreadRunning.store(0, std::memory_order_relaxed);
    return NULL;
}

static void tvStartRfbEventThread(void) {
    if (gRfbEventThreadRunning.exchange(1, std::memory_order_acq_rel))
        return;
    int rc = pthread_create(&gRfbEventThread, NULL, tvRfbEventThreadMain, NULL);
    if (rc != 0) {
        gRfbEventThreadRunning.store(0, std::memory_order_relaxed);
        TVPrintError("Failed to create VNC event thread (rc=%d)", rc);
        exit(EXIT_FAILURE);
    }
}

static void tvStopRfbEventThread(void) {
    if (!gRfbEventThreadRunning.exchange(0, std::memory_order_acq_rel))
        return;
    if (gRfbEventThread) {
        if (!pthread_equal(gRfbEventThread, pthread_self()))
            pthread_join(gRfbEventThread, NULL);
        gRfbEventThread = 0;
    }
}

static void initializeAndRunRfbServer(void) {
    rfbInitServer(gScreen);
    TVLog(@"VNC server initialized on port %d, %dx%d, name '%@'", gPort, gWidth, gHeight, gDesktopName);

    if (isRepeaterEnabled()) {
        static CFTimeInterval sRetryInterval = 0.0;
        const char *envRetryInterval = getenv("TROLLVNC_REPEATER_RETRY_INTERVAL");
        if (envRetryInterval) {
            sRetryInterval = atof(envRetryInterval);
        }

        static rfbClientPtr sClient = NULL;
        if (gRepeaterMode == 2) {
            TVLog(@"VNC server running in repeater mode");
            static NSString *sRepeaterId = [NSString stringWithFormat:@"%d", gRepeaterId];
            const char *repeaterId = [sRepeaterId UTF8String];
            sClient = rfbUltraVNCRepeaterMode2Connection(gScreen, gRepeaterHost, gRepeaterPort, repeaterId);
        } else {
            TVLog(@"VNC server running in viewer mode");
            sClient = rfbReverseConnection(gScreen, gRepeaterHost, gRepeaterPort);
        }

        if (!sClient) {
            TVPrintError("Failed to establish reverse connection to %s", gRepeaterHost);
            if (sRetryInterval > 0)
                CFRunLoopRunInMode(kCFRunLoopDefaultMode, sRetryInterval, false);
            exit(EXIT_FAILURE);
        }

        TVClientState *st = tvGetClientState(sClient);
        if (st) {
            st->isRepeaterClient = YES;
        }

        TVLog(@"Reverse connection established to %s", gRepeaterHost);

        // Start background event thread to pump events while in reverse mode
        tvStartRfbEventThread();
    } else {
        // Run VNC in background thread
        rfbRunEventLoop(gScreen, cSelectTimeout, TRUE);
    }

    // Start Bonjour advertisement after server is ready
    startBonjour();
}

static void handleSignal(int signum) {
    (void)signum;
    TVLog(@"Signal %d received", signum);

    // Best-effort: stop runloop to unwind main and allow cleanup.
    CFRunLoopStop(CFRunLoopGetMain());
}

static void installSignalHandlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handleSignal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

static void installTerminationHandlers(void) {
    atexit_b(^(void) {
#if !TARGET_OS_SIMULATOR
        if (gRestoreAssist) {
            gRestoreAssist = NO;
            [PSAssistiveTouchSettingsDetail setEnabled:NO];
        }
#endif
    });
}

#pragma mark - Logging

BOOL tvncLoggingEnabled = YES;
BOOL tvncVerboseLoggingEnabled = NO;

#define LOCK(mutex) pthread_mutex_lock(&(mutex))
#define UNLOCK(mutex) pthread_mutex_unlock(&(mutex))

static MUTEX(logMutex);
static int logMutex_initialized = 0;

static void rfbCustomLog(const char *format, ...) {
    va_list args;
    char buf[256];
    time_t log_clock;

    if (!tvncLoggingEnabled)
        return;

    if (!logMutex_initialized) {
        INIT_MUTEX(logMutex);
        logMutex_initialized = 1;
    }

    LOCK(logMutex);
    va_start(args, format);

    time(&log_clock);
    strftime(buf, 255, "%Y-%m-%d %X ", localtime(&log_clock));
    fprintf(stderr, "%s", buf);

    /* If format ends with a \n, replace with \r\n */
    const char *fmt_to_use = format;
    char *fmt_copy = NULL;
    if (format) {
        size_t flen = strlen(format);
        if (flen > 0 && format[flen - 1] == '\n') {
            fmt_copy = (char *)malloc(flen + 2);
            if (fmt_copy) {
                memcpy(fmt_copy, format, flen - 1);
                fmt_copy[flen - 1] = '\r';
                fmt_copy[flen] = '\n';
                fmt_copy[flen + 1] = '\0';
                fmt_to_use = fmt_copy;
            }
        }
    }

    vfprintf(stderr, fmt_to_use, args);
    fflush(stderr);

    if (fmt_copy)
        free(fmt_copy);

    va_end(args);
    UNLOCK(logMutex);
}

static void setupRfbLogging(void) { rfbLog = rfbErr = rfbCustomLog; }

#pragma mark - Main Procedure

#define REQUIRED_UID 501
#define REQUIRED_GID 501

static void dropPrivileges(void) {
    if (isatty(STDIN_FILENO)) {
        return;
    }

    int rc;
    if (getuid() != REQUIRED_UID) {
        rc = setuid(REQUIRED_UID);
        if (rc != 0) {
            TVPrintError("Failed to set uid to %d: %d", REQUIRED_UID, rc);
            exit(EXIT_FAILURE);
        }
    }

    if (getgid() != REQUIRED_GID) {
        rc = setgid(REQUIRED_GID);
        if (rc != 0) {
            TVPrintError("Failed to set gid to %d: %d", REQUIRED_GID, rc);
            // exit(EXIT_FAILURE);
        }
    }
}

static void cleanupAndExit(int code) {
    // Stop auto discovery
    stopBonjour();

    // Clear all user notifications
    [[BulletinManager sharedManager] revokeAllNotifications];

    // Stop control socket if any
    tvStopControlSocket();

    // Stop event thread if running
    tvStopRfbEventThread();

    if (gFileTransferRegistered) {
        rfbUnregisterTightVNCFileTransferExtension();
    }

    if (gScreen) {
        rfbShutdownServer(gScreen, YES);
        rfbScreenCleanup(gScreen);
        gScreen = NULL;
    }

    // There’s no need to free other resources because we’re going to exit the process. Yay!
    exit(code);
}

#ifdef THEBOOTSTRAP
#define SINGLETON_PARENT_NAME "trollvncmanager"
#define SINGLETON_MARKER_PATH "/var/mobile/Library/Caches/com.82flex.trollvnc.server.pid"

static void monitorParentProcess(void) {
    if (isatty(STDIN_FILENO)) {
        return;
    }

    static pid_t ppid = getppid();
    if (ppid == 1) {
        return;
    }

    static dispatch_source_t source =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, ppid, DISPATCH_PROC_EXIT | DISPATCH_PROC_SIGNAL,
                               dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));

    dispatch_source_set_event_handler(source, ^{
        if (dispatch_source_get_data(source) & DISPATCH_PROC_EXIT) {
            dispatch_source_cancel(source);
            TVPrintError("Parent process %d exited", ppid);
            exit(EXIT_SUCCESS);
        } else if (kill(ppid, 0) == -1 && errno == ESRCH) {
            dispatch_source_cancel(source);
            TVPrintError("Parent process %d is gone", ppid);
            exit(EXIT_SUCCESS);
        }
    });

    dispatch_resume(source);
}

static void monitorSelfAndRestartIfVnodeDeleted(const char *executable) {
    int myHandle = open(executable, O_EVTONLY);
    if (myHandle <= 0) {
        return;
    }

    static unsigned long monitorMask = DISPATCH_VNODE_DELETE;
    static dispatch_source_t monitorSource;
    monitorSource =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, myHandle, monitorMask, dispatch_get_main_queue());

    dispatch_source_set_event_handler(monitorSource, ^{
        unsigned long flags = dispatch_source_get_data(monitorSource);
        if (flags & DISPATCH_VNODE_DELETE) {
            dispatch_source_cancel(monitorSource);
            exit(EXIT_SUCCESS);
        }
    });

    dispatch_resume(monitorSource);
}

static void ensureSingleton(const char *argv[]) {
    if (isatty(STDIN_FILENO)) {
        return;
    }

    if (!argv || !argv[0] || argv[0][0] != '/') {
        return;
    }

    monitorSelfAndRestartIfVnodeDeleted(argv[0]);

    NSString *markerPath = @SINGLETON_MARKER_PATH;
    const char *cMarkerPath = [markerPath fileSystemRepresentation];

    // Open file for read/write, create if doesn't exist
    static int lockFD = open(cMarkerPath, O_RDWR | O_CREAT, 0644);
    if (lockFD == -1) {
        TVPrintError("Failed to open lock file: %s", strerror(errno));
        exit(EXIT_FAILURE);
    }

    // Try to acquire an exclusive lock
    struct flock fl;
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0; // Lock entire file

    if (fcntl(lockFD, F_SETLK, &fl) == -1) {
        // Lock already held by another process
        TVPrintError("Another instance is already running");
        close(lockFD);
        exit(EXIT_FAILURE);
    }

    // Truncate the file to clear any previous content
    if (ftruncate(lockFD, 0) == -1) {
        TVPrintError("Failed to truncate lock file: %s", strerror(errno));
        // Continue anyway
    }

    // Write PID to file
    pid_t pid = getpid();
    char pidStr[16];
    int len = snprintf(pidStr, sizeof(pidStr), "%d\n", pid);
    if (write(lockFD, pidStr, len) != len) {
        TVPrintError("Failed to write PID to lock file: %s", strerror(errno));
        // Continue anyway
    }

    // Keep the file descriptor open to maintain the lock
    // It will be automatically closed when the process exits
    fchown(lockFD, 501, 501);
}
#endif

int main(int argc, const char *argv[]) {

    /* Drop privileges: this program should run as mobile */
    dropPrivileges();

    @autoreleasepool {
        parseCLI(argc, argv);

#ifdef THEBOOTSTRAP
        monitorParentProcess();
        ensureSingleton(argv);
#endif
    }

    /* Do nothing but keep the runloop alive */
    if (!gEnabled) {
#ifdef THEBOOTSTRAP
        // Keep only the loopback status socket available while VNC/HTTP are disabled.
        tvStartControlSocketIfNeeded();
#endif
        CFRunLoopRun();
        return EXIT_SUCCESS;
    }

    @autoreleasepool {
        setupGeometry();
        setupOrientationObserver();

        setupRfbLogging();
        setupRfbScreen(argc, argv);
        setupRfbEventHandlers();
        setupRfbClassicAuthentication();
        setupRfbCutTextHandlers();
        setupRfbServerSideCursor();
        setupRfbHttpServer();
        setupRfbFileTransferExtension();

        prepareBulletinManager();
        prepareClipboardManager();
        prepareScreenCapturer();

        initializeAndRunRfbServer();

        installSignalHandlers();
        installTerminationHandlers();

        tvStartControlSocketIfNeeded();
    }

    CFRunLoopRun();
    cleanupAndExit(EXIT_SUCCESS);

    return EXIT_SUCCESS;
}
