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
