MIRROR_FROM_REP_DIR := lib/import/import-expat.mk \
                       lib/symbols/expat

content: $(MIRROR_FROM_REP_DIR)

$(MIRROR_FROM_REP_DIR):
	$(mirror_from_rep_dir)

PORT_DIR := $(call port_dir,$(REP_DIR)/ports/expat)

content: include

include:
	mkdir -p $@
	cp -r $(PORT_DIR)/include/* $@

content: LICENSE expat.pc

LICENSE:
	cp $(PORT_DIR)/src/lib/expat/contrib/COPYING $@

VERSION := $(shell sed -n 's/VERSION.*:=[ ]*\(.*\)/\1/p' $(REP_DIR)/ports/expat.port)

include $(GENODE_DIR)/repos/libports/recipes/api/pkgconfig.inc
