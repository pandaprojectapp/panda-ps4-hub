# Panda PS4 Hub — homebrew для PS4 (OpenOrbis)
#
# Требуется:
#   OO_PS4_TOOLCHAIN  — каталог OpenOrbis toolchain
#   LLVM_DIR          — каталог с clang/clang++/ld.lld (чистый LLVM, не Apple)
#   MBEDTLS_DIR       — исходники mbedTLS 2.28
#
# make            — собрать .pkg
# make clean

TITLE       := Panda PS4 Hub
VERSION     := 3.06
TITLE_ID    := BREW00201
CONTENT_ID  := IV0000-BREW00201_00-PS4HUB0000000000

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
HOST_BIN    ?= $(if $(filter Darwin,$(shell uname -s)),macos,linux)
TOOLS       := $(TOOLCHAIN)/bin/$(HOST_BIN)
LLVM        := $(LLVM_DIR)
MBEDTLS     := $(MBEDTLS_DIR)
OUTDIR      := build
OBJDIR      := $(OUTDIR)/obj

LIBS        := -lc -lkernel -lc++ -lSDL2 -lSDL2_image \
               -lSceUserService -lSceVideoOut -lSceAudioOut -lScePad \
               -lSceSysmodule -lSceSystemService -lSceNet -lSceHttp -lSceSsl \
               -lSceNetCtl -lSceMsgDialog -lSceSaveData -lSceRandom -lSceImeDialog

CFLAGS      := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -fno-omit-frame-pointer -O2 -g "-ffile-prefix-map=$(CURDIR)=." -ffile-prefix-map=$(HOME)=~ \
               -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include \
               -Isrc -Isrc/crypto -isystem $(TOOLCHAIN)/include/SDL2 -I$(MBEDTLS)/include -DMBEDTLS_CONFIG_FILE='"mbedtls_config.h"' \
               -Wall -Wno-unused-parameter -Wno-sign-compare -MMD -MP
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr \
               -L$(TOOLCHAIN)/lib $(LIBS) $(TOOLCHAIN)/lib/crt1.o

SRCS        := $(wildcard src/*.c src/*/*.c)
MBEDTLS_ALL := $(notdir $(wildcard $(MBEDTLS)/library/*.c))
MBEDTLS_EXCL := net_sockets.c timing.c threading.c ssl_cache.c ssl_cookie.c x509_csr.c \
                x509_create.c x509write.c x509write_crt.c x509write_csr.c pkcs5.c pkcs7.c pkcs12.c \
                psa_crypto.c psa_crypto_aead.c psa_crypto_cipher.c psa_crypto_client.c \
                psa_crypto_driver_wrappers.c psa_crypto_ecp.c psa_crypto_ffdh.c psa_crypto_hash.c \
                psa_crypto_mac.c psa_crypto_pake.c psa_crypto_random.c psa_crypto_rsa.c \
                psa_crypto_se.c psa_crypto_slot_management.c psa_crypto_storage.c psa_its_file.c psa_util.c \
                ssl_tls13_keys.c ssl_tls13_generic.c ssl_tls13_client.c ssl_tls13_server.c \
                ssl_debug_helpers_generated.c mps_reader.c mps_trace.c ecp_curves_new.c \
                lmots.c lms.c aria.c chachapoly.c chacha20.c poly1305.c nist_kw.c cmac.c

MBEDTLS_SRCS := $(filter-out $(MBEDTLS_EXCL),$(MBEDTLS_ALL))
MBEDTLS_OBJS := $(addprefix $(OBJDIR)/mbedtls/,$(MBEDTLS_SRCS:.c=.o))

OBJS        := $(patsubst src/%.c,$(OBJDIR)/%.o,$(SRCS))

# SMB и NFS для сетевой папки (LGPL-2.1, см. third_party/*/LICENCE*)
SMB2_SRCS   := $(wildcard third_party/libsmb2/lib/*.c)
NFS_SRCS    := $(wildcard $(addprefix third_party/libnfs/,lib/*.c mount/*.c nfs/*.c nfs4/*.c portmap/*.c nlm/*.c nsm/*.c rquota/*.c))
TP_OBJS     := $(patsubst third_party/%.c,$(OBJDIR)/tp/%.o,$(SMB2_SRCS) $(NFS_SRCS))
SMB2_CFLAGS := -DHAVE_CONFIG_H -DPS4_PLATFORM -Ithird_party/libsmb2/include -Ithird_party/libsmb2/include/smb2 -Ithird_party/libsmb2/lib
NFS_CFLAGS  := -DHAVE_CONFIG_H -DPS4_PLATFORM -Ithird_party/libnfs/include -Ithird_party/libnfs/include/nfsc \
               $(addprefix -Ithird_party/libnfs/,mount nfs nfs4 portmap nlm nsm rquota)
ASSETS      := assets/font.ttf assets/font_bold.ttf assets/cacert.pem assets/rpi.bin assets/genres.tsv
ASSETS_OUT  := $(addprefix $(OUTDIR)/,$(ASSETS))
LIBMODULES  := $(wildcard sce_module/*)

all: $(OUTDIR)/$(CONTENT_ID).pkg

$(OUTDIR)/$(CONTENT_ID).pkg: $(OUTDIR)/pkg.gp4
	$(TOOLS)/PkgTool.Core pkg_build $< $(OUTDIR)

$(OUTDIR)/pkg.gp4: $(OUTDIR)/eboot.bin $(OUTDIR)/sce_sys/param.sfo $(OUTDIR)/sce_sys/icon0.png \
                   $(OUTDIR)/sce_sys/about/right.sprx $(addprefix $(OUTDIR)/,$(LIBMODULES)) $(ASSETS_OUT)
	cd $(OUTDIR) && $(TOOLS)/create-gp4 -out pkg.gp4 --content-id=$(CONTENT_ID) --files "$(patsubst $(OUTDIR)/%,%,$^)"

$(OUTDIR)/sce_sys/param.sfo: Makefile
	@mkdir -p $(dir $@)
	$(TOOLS)/PkgTool.Core sfo_new $@
	$(TOOLS)/PkgTool.Core sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 1
	$(TOOLS)/PkgTool.Core sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)'
	$(TOOLS)/PkgTool.Core sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value 0
	$(TOOLS)/PkgTool.Core sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value 'gd'
	$(TOOLS)/PkgTool.Core sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)'
	$(TOOLS)/PkgTool.Core sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
	$(TOOLS)/PkgTool.Core sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value 0
	$(TOOLS)/PkgTool.Core sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)'
	$(TOOLS)/PkgTool.Core sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)'
	$(TOOLS)/PkgTool.Core sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)'

$(OUTDIR)/sce_sys/about/right.sprx: sce_sys/about/right.sprx
	@mkdir -p $(dir $@)
	cp $< $@

$(OUTDIR)/sce_sys/icon0.png: assets/icon0.png
	@mkdir -p $(dir $@)
	cp $< $@

$(OUTDIR)/sce_module/%.prx: sce_module/%.prx
	@mkdir -p $(dir $@)
	cp $< $@

$(OUTDIR)/assets/%: assets/%
	@mkdir -p $(dir $@)
	cp $< $@

$(OUTDIR)/eboot.bin: $(OBJS) $(MBEDTLS_OBJS) $(TP_OBJS)
	$(LLVM)/ld.lld $(OBJS) $(MBEDTLS_OBJS) $(TP_OBJS) -o $(OUTDIR)/ps4hub.elf $(LDFLAGS)
	$(TOOLS)/create-fself -in=$(OUTDIR)/ps4hub.elf -out=$(OUTDIR)/ps4hub.oelf --eboot "$@" --paid 0x3800000000000011

$(OBJDIR)/mbedtls/%.o: $(MBEDTLS)/library/%.c
	@mkdir -p $(dir $@)
	$(LLVM)/clang $(CFLAGS) -w -I$(MBEDTLS)/library -c -o $@ $<

$(OBJDIR)/tp/libsmb2/%.o: third_party/libsmb2/%.c
	@mkdir -p $(dir $@)
	$(LLVM)/clang $(CFLAGS) -w $(SMB2_CFLAGS) -c -o $@ $<

$(OBJDIR)/tp/libnfs/%.o: third_party/libnfs/%.c
	@mkdir -p $(dir $@)
	$(LLVM)/clang $(CFLAGS) -w $(NFS_CFLAGS) -c -o $@ $<

# vfs.c видит заголовки обеих библиотек
$(OBJDIR)/sys/vfs.o: CFLAGS += -Ithird_party/libsmb2/include -Ithird_party/libnfs/include

$(OBJDIR)/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(LLVM)/clang $(CFLAGS) -c -o $@ $<

clean:
	rm -rf $(OUTDIR)

.PHONY: all clean

-include $(OBJS:.o=.d)
