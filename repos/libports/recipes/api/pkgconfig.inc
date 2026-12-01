PKGCONFIG_CFLAGS ?= '-I$${includedir}'
PKGCONFIG_LIBS   ?= -l:$*.lib.so

%.pc:
	@(echo "depot_api_dir=DEPOT_API_DIR"; \
	  echo 'includedir=$${depot_api_dir}/include'; \
	  echo ""; \
	  echo "Name: $*"; \
	  echo "Description: $*"; \
	  echo "Version: $(VERSION)"; \
	  echo 'Libs: $(subst ',,${PKGCONFIG_LIBS})'; \
	  echo 'Cflags: $(subst ',,${PKGCONFIG_CFLAGS})'; \
	) > $@
