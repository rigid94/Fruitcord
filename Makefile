# make            build/fruitcord.elf (needs phoned running on the console)
# make release    build/install-fruitcord.elf
# make dist       build/dist/fruitcord.elf: the same installer under the name a GitHub release carries
# make send PS5=<console ip>
# make test       the PC tests (no network, no console)
# make live       PC checks against Discord's real servers that need no account (TLS, certificates, the gateway's hello)
# make ta         rewrite net/trust_anchors.h from the build image's root certificates
# On Windows: build.ps1 runs these in Docker.
# Needs FruitBasket's source for its SDK (see FRUITBASKET below).
APP := fruitcord
NET_SRCS := net/conn.c net/http.c net/ws.c net/rng.c
DC_SRCS  := discord/json.c discord/text.c discord/model.c discord/rest.c discord/gateway.c discord/ready.c discord/pic.c
SETUP_SRCS := setup/setup.c
VOICE_SRCS := voice/voice.c voice/mic.c
# voice chat's libraries (tools/voice-libs.sh builds them from their own repositories into build/voice/<ps5|pc>):
# Discord's libdave with mlspp and libcrypto under it, and libopus. C++ inside, so the C++ runtime is linked too.
V := build/voice
vlibs = $(addprefix $(V)/$(1)/lib/,libdave.a libmlspp.a libhpke.a libtls_syntax.a libbytes.a libcrypto.a libopus.a)
APP_SRCS := $(NET_SRCS) $(DC_SRCS) $(SETUP_SRCS) $(VOICE_SRCS)
APP_CFLAGS := -Inet -Idiscord -Isetup -Ivoice -Ivendor/bearssl/inc -I$(V)/ps5/include -DDAVE_STATIC -Wno-deprecated-declarations
APP_LIBS := build/libbearssl.a $(call vlibs,ps5) -lSceNet -lSceRandom -lc++ -lc++abi -lunwind
# FruitBasket's source (its SDK builds the app): a clone next to this folder, or FRUITBASKET=/path/to/FruitBasket
FRUITBASKET ?= ../FruitBasket
ifeq ($(wildcard $(FRUITBASKET)/sdk/app.mk),)
$(error FruitBasket not found at $(FRUITBASKET): git clone --branch v0.3.0 https://github.com/hadobedo/FruitBasket next to this folder, or set FRUITBASKET=)
endif
export FRUITBASKET
# the PC tests (the SDK's own "make test" is for a single test.c: APP_TEST hands the target to the rules below)
TESTS := test_json test_text test_model test_rest test_pic test_gateway test_voice test_app
APP_TEST := $(addprefix build/host/,$(TESTS))
include $(FRUITBASKET)/sdk/app.mk

HDRS := net/net.h net/trust_anchors.h $(wildcard discord/*.h setup/*.h voice/*.h)
$(B)/$(APP).elf: $(B)/libbearssl.a $(HDRS) $(B)/mic_cave.h $(V)/ps5/lib/libdave.a

$(V)/%/lib/libdave.a:
	sh tools/voice-libs.sh $*
voice-libs: $(V)/ps5/lib/libdave.a $(V)/pc/lib/libdave.a
# the microphone's two functions for the game's process, as bytes (voice/mic.c)
$(B)/mic_cave.h: voice/mic_cave.c tools/mkcave.py | $(B)
	python3 tools/mkcave.py $< $@

# ---- BearSSL (vendor/bearssl, MIT): one static library for the console, one for the PC tests
BR_SRCS := $(wildcard vendor/bearssl/src/*.c vendor/bearssl/src/*/*.c)
BR_FLAGS := -O2 -w -Ivendor/bearssl/inc -Ivendor/bearssl/src
vpath %.c $(sort $(dir $(BR_SRCS)))
BR_OBJS := $(patsubst %.c,$(B)/br/%.o,$(notdir $(BR_SRCS)))
$(B)/br/%.o: %.c
	@mkdir -p $(B)/br
	@$(CC) -target x86_64-sie-ps5 $(BR_FLAGS) -c -o $@ $<
$(B)/libbearssl.a: $(BR_OBJS)
	@rm -f $@
	@llvm-ar rcs $@ $(BR_OBJS)

# ---- PC builds
HB := $(B)/host
HOSTCC ?= cc
HOST_CFLAGS := -std=gnu11 -O1 -g -Wall -Wno-unused-function -Wno-deprecated-declarations -D_GNU_SOURCE -Inet -Idiscord -Isetup -Ivoice -Itests -Ivendor/bearssl/inc -I$(V)/pc/include -DDAVE_STATIC
HOST_VLIBS := $(call vlibs,pc) -lstdc++ -lm
HBR_OBJS := $(patsubst %.c,$(HB)/br/%.o,$(notdir $(BR_SRCS)))
$(HB)/br/%.o: %.c
	@mkdir -p $(HB)/br
	@$(HOSTCC) $(BR_FLAGS) -c -o $@ $<
$(HB)/libbearssl.a: $(HBR_OBJS)
	@rm -f $@
	@ar rcs $@ $(HBR_OBJS)

$(HB)/live_tls: tests/live_tls.c $(NET_SRCS) $(HDRS) $(HB)/libbearssl.a
	$(HOSTCC) $(HOST_CFLAGS) -o $@ tests/live_tls.c $(NET_SRCS) $(HB)/libbearssl.a
live: $(HB)/live_tls
	$(HB)/live_tls

# the tests: built with the address and undefined-behavior sanitizers, against a fake server on 127.0.0.1 (tests/fake_discord.c)
SAN ?= -fsanitize=address,undefined -fno-omit-frame-pointer
T_HDRS := $(HDRS) $(wildcard tests/*.h)
$(HB)/test_json: tests/test_json.c discord/json.c
$(HB)/test_text: tests/test_text.c discord/text.c
$(HB)/test_model: tests/test_model.c discord/json.c discord/text.c discord/model.c discord/ready.c
$(HB)/test_rest: tests/test_rest.c tests/fake_discord.c discord/json.c discord/rest.c $(NET_SRCS) $(HB)/libbearssl.a
$(HB)/test_pic: tests/test_pic.c tests/fake_discord.c discord/json.c discord/pic.c $(NET_SRCS) $(HB)/libbearssl.a
$(HB)/test_gateway: tests/test_gateway.c tests/fake_gateway.c discord/json.c discord/gateway.c $(NET_SRCS) $(HB)/libbearssl.a
$(HB)/test_voice: tests/test_voice.c tests/fake_voice.c voice/voice.c discord/json.c $(NET_SRCS) $(HB)/libbearssl.a $(V)/pc/lib/libdave.a
$(HB)/test_app: tests/test_app.c tests/fake_discord.c tests/fake_gateway.c tests/fake_voice.c tests/phone_stub.c app.c $(DC_SRCS) $(SETUP_SRCS) $(VOICE_SRCS) $(NET_SRCS) $(HB)/libbearssl.a $(B)/app_gen.h $(V)/pc/lib/libdave.a
$(HB)/test_%: $(T_HDRS)
	@mkdir -p $(HB)
	$(HOSTCC) $(HOST_CFLAGS) $(SAN) -I$(RT) -I$(B) -o $@ $(filter %.c,$^) $(filter %.a,$^) $(if $(filter %libdave.a,$^),$(HOST_VLIBS)) -lpthread -lm
test: $(addprefix $(HB)/,$(TESTS))
	@for t in $(TESTS); do echo "== $$t"; $(HB)/$$t || exit 1; done; echo "all tests passed"

ta:
	sh tools/mkta.sh

# the installer under the name the releases and the store's mirrors.json use
dist: release
	@mkdir -p $(B)/dist
	cp $(B)/install-$(APP).elf $(B)/dist/fruitcord.elf

.PHONY: live test ta voice-libs dist
