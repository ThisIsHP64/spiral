# sdkcompat

Link-time fixes that let the official Theos SDKs (oldest available: iPhoneOS 9.3 and 10.3) build armv7 binaries for iOS 5.1.1. Spiral builds with **iPhoneOS 10.3**, because the 9.3 SDK in the Theos repo is also missing `liblaunch.tbd`.

## libsystem_c_ios5.tbd (generated)

Starting with iOS 7, routines such as `memcpy`, `memset` and `strcmp` live in `libsystem_platform` and are exported through renamed re-exports (`_strcmp` points to `__platform_strcmp`). The tbd v1 stubs in the Theos SDKs cannot express renamed re-exports, so these symbols are missing entirely and links fail with `Undefined symbols ... _strcmp`.

On iOS 5 the same routines are exported directly by `/usr/lib/system/libsystem_c.dylib`. `gen_libsystem_c.py` copies the installed SDK's own `libsystem_c.tbd` and adds one armv7 export block with exactly the routines the SDK routes through `__platform_*` and exports nowhere else (plus the `memcpy` and `bcmp` aliases). The full copy matters: a stub with the same install name replaces the SDK's `libsystem_c` during linking, so a partial list would hide `snprintf`, the stack guard and the rest.

The output goes to `sdkcompat/out/` (gitignored), so no Apple symbol lists are committed:

```sh
python3 sdkcompat/gen_libsystem_c.py "$THEOS/sdks/iPhoneOS10.3.sdk" sdkcompat/out
```

Then link with:

```make
ADDITIONAL_LDFLAGS += -L$(SPIRAL_ROOT)/sdkcompat/out -lsystem_c_ios5
```

The resulting binary loads `/usr/lib/system/libsystem_c.dylib` directly. That image exists in every iOS 5.1.1 shared cache, so this is safe on all Spiral targets.

## NSObject in CoreFoundation (generated)

iOS 6 moved the `NSObject` class from CoreFoundation into libobjc, and every Theos SDK describes the newer layout. Any Objective-C class linked against them, even one that only subclasses `PSListController`, asks libobjc for `_OBJC_METACLASS_$_NSObject`. On iOS 5.1.1 it then fails to load with `Symbol not found: _OBJC_METACLASS_$_NSObject ... Expected in: /usr/lib/libobjc.A.dylib`.

`gen_nsobject.py` writes two shadow stubs into the same `out/` directory: the SDK's `libobjc.tbd` without `NSObject`, and the SDK's `CoreFoundation.tbd` plus an armv7 block exporting it:

```sh
python3 sdkcompat/gen_nsobject.py "$THEOS/sdks/iPhoneOS10.3.sdk" sdkcompat/out
```

Objective-C targets pass the directory to the linker as both a library and a framework path. Pass it in `LDFLAGS` only: in `CFLAGS` the `-F` would hide CoreFoundation's headers.

```make
ADDITIONAL_LDFLAGS += -L$(SPIRAL_ROOT)/sdkcompat/out -F$(SPIRAL_ROOT)/sdkcompat/out -lsystem_c_ios5
```

`llvm-objdump --macho --bind` should then show `NSObject` bound to `CoreFoundation`.

## crt1.3.1.o (built from crt1.S)

For deployment targets below iOS 6, ld64 links executables against the startup object `crt1.3.1.o`, which no current SDK ships. Without it, ld warns `Csu support file -lcrt1.3.1.o not found, changing to target iOS 7.0` and emits `LC_MAIN`, which the iOS 5 dyld can't start: the process segfaults immediately. `crt1.S` is Spiral's own minimal startup routine. It reads argc, argv, envp and the apple strings from the stack dyld hands over, fills in `NXArgc`, `NXArgv`, `environ` and `__progname`, publishes them through `__DATA,__program_vars` for libSystem, then calls `main` and `exit`. Executables linked with `-L sdkcompat/out` pick it up automatically and get `LC_UNIXTHREAD`. This was verified on the emulator (argv, environment, progname and exit status).

Build all three shims with:

```sh
make -C sdkcompat
```
