# Use the shared font when present in a developer checkout. Public exports
# contain the generator, so generate the header inside this build's output.
FONT_HEADER := $(CAST)/lxfont.h
ifeq ($(wildcard $(FONT_HEADER)),)
FONT_HEADER := $(FONT_BUILD)/include/lxfont.h
$(FONT_HEADER): $(CAST)/mkfont.py /usr/share/fonts/inter/InterVariable.ttf
	@mkdir -p "$(@D)"
	@set -eu; tmp=$$(mktemp "$@.XXXXXX"); trap 'rm -f "$$tmp"' EXIT; \
	    python3 "$<" "$$tmp"; chmod 644 "$$tmp"; mv "$$tmp" "$@"
endif
