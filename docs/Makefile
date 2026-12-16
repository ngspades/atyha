# Build the Atyha documentation from the Typst sources in src/ (the layout
# comes from ngspades/protocol's).
#
#   make site      the website into site/ (HTML, style.css, 404.html) and every
#                  PDF into site/pdf/
#   make check     site, then the link check
#   make clean     remove site/
#   make publish   push site/ to the gh-pages branch (GitHub Pages serves it)
#
# Needs Typst 0.15 or later (HTML export is still experimental there) and
# Python 3. Nothing else.

TYPST   := tools/typst.sh
PAGES   := index eli5 start agents protocol security typescript c go rust csharp godot
SITE    := site
BOOK    := $(SITE)/pdf/atyha.pdf
HTMLOPT := --root .. --features html --format html --input target=html
SRC     := $(wildcard src/*.typ src/pages/*.typ)

HTML := $(SITE)/index.html $(foreach p,$(filter-out index,$(PAGES)),$(SITE)/$(p).html $(SITE)/$(p)/index.html)
PDFS := $(foreach p,$(PAGES),$(SITE)/pdf/$(p).pdf) $(BOOK)

.PHONY: all site check clean publish
all: site

site: $(HTML) $(SITE)/404.html $(SITE)/style.css $(SITE)/banner.png $(SITE)/.nojekyll $(PDFS)

# The Rust guide includes the actual Cargo example, not a second copy.
$(SITE)/rust.html $(SITE)/rust/index.html $(SITE)/pdf/rust.pdf $(BOOK): ../rust/examples/room.rs

# /page.html is compiled for relative links from the site root, /page/index.html
# for relative links one directory down (GitHub Pages serves either for /page).
$(SITE)/index.html: src/index.typ $(SRC)
	@mkdir -p $(SITE)
	$(TYPST) $(HTMLOPT) --input page=index --input depth=0 $< $@

$(SITE)/%.html: src/%.typ $(SRC)
	@mkdir -p $(SITE)
	$(TYPST) $(HTMLOPT) --input page=$* --input depth=0 $< $@

$(SITE)/%/index.html: src/%.typ $(SRC)
	@mkdir -p $(SITE)/$*
	$(TYPST) $(HTMLOPT) --input page=$* --input depth=1 $< $@

# Served from any path on a missing page, so its links are absolute.
$(SITE)/404.html: src/404.typ $(SRC)
	@mkdir -p $(SITE)
	$(TYPST) $(HTMLOPT) --input base=/atyha/ $< $@

$(SITE)/style.css: src/style.css
	@mkdir -p $(SITE)
	cp $< $@

$(SITE)/banner.png: banner.png
	@mkdir -p $(SITE)
	cp $< $@

# Without it GitHub Pages would run Jekyll over the pushed branch.
$(SITE)/.nojekyll:
	@mkdir -p $(SITE)
	touch $@

$(SITE)/pdf/%.pdf: src/%.typ $(SRC)
	@mkdir -p $(SITE)/pdf
	$(TYPST) --root .. --input page=$* $< $@

$(BOOK): src/all.typ $(SRC)
	@mkdir -p $(SITE)/pdf
	$(TYPST) --root .. --input combined=1 $< $@

check: site
	python3 tools/linkcheck.py $(SITE)

clean:
	rm -rf $(SITE)

publish: site
	@printf 'Force-push %s/ to the gh-pages branch of origin? [y/N] ' $(SITE); read a; [ "$$a" = y ]
	tools/publish.sh $(SITE) gh-pages
