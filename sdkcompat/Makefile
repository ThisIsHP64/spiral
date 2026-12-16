# generates every link time shim spiral needs into out/ (gitignored); see README.md
THEOS ?= $(HOME)/theos
SDK ?= $(THEOS)/sdks/iPhoneOS10.3.sdk
CLANG := $(THEOS)/toolchain/linux/iphone/bin/clang

.PHONY: all clean
all: out/libsystem_c_ios5.tbd out/libobjc.tbd out/crt1.3.1.o

out/libsystem_c_ios5.tbd: gen_libsystem_c.py
	python3 gen_libsystem_c.py "$(SDK)" out

out/libobjc.tbd: gen_nsobject.py
	python3 gen_nsobject.py "$(SDK)" out

out/crt1.3.1.o: crt1.S
	@mkdir -p out
	$(CLANG) -target armv7-apple-ios5.0 -c $< -o $@

clean:
	rm -rf out
