# Optional: select with contrib/bootstrap --enable-iovideodecode.
IOVIDEODECODE_VERSION := c0f2abd80d08e9b1ed54b2c18ed45e7ec70d3e8a
IOVIDEODECODE_URL := https://github.com/doctashay/IOVideoDecode/archive/$(IOVIDEODECODE_VERSION).tar.gz

ifeq ($(call need_pkg,"iovideodecode >= 1.4.0"),)
PKGS_FOUND += iovideodecode
endif

$(TARBALLS)/IOVideoDecode-$(IOVIDEODECODE_VERSION).tar.gz:
	$(call download_pkg,$(IOVIDEODECODE_URL),iovideodecode)

.sum-iovideodecode: IOVideoDecode-$(IOVIDEODECODE_VERSION).tar.gz

iovideodecode: IOVideoDecode-$(IOVIDEODECODE_VERSION).tar.gz .sum-iovideodecode
	$(UNPACK)
	$(MOVE)

.iovideodecode: iovideodecode
	$(MAKE) -C $< CC="$(CC)" AR="$(AR)" CPPFLAGS="$(CPPFLAGS)" \
		CFLAGS="$(CFLAGS) -fPIC" BUILD=build build/libIOVideoDecode.a
	mkdir -p "$(PREFIX)/lib/pkgconfig" "$(PREFIX)/include/IOVideoDecode"
	cp $</build/libIOVideoDecode.a "$(PREFIX)/lib/"
	cp $</include/IOVideoDecode/*.h "$(PREFIX)/include/IOVideoDecode/"
	sed -e 's|@REQUIRES@||g' -e 's|@PREFIX@|$(PREFIX)|g' -e 's|@VERSION@|1.4.0|g' \
		$</iovideodecode.pc.in > "$(PREFIX)/lib/pkgconfig/iovideodecode.pc"
	touch $@
