# Extra objects for the videocodec shim (see ./README.md).
#
# NONE, and that is correct: the whole compatibility layer is header-only
# (shadow headers in include/ plus one force-included early header), because
# the vendored stack only needed API/type fixups, not new translation units.
# Everything the stubs do is `static inline` in a header, so there is nothing to
# link and no symbol to resolve at module link time.
#
# If a shim ever needs real code (e.g. an SMI/LARB clock wrapper that has to
# keep per-larb state), add the object with the module-prefixed form the in-tree
# build (kernel/6.18/vpu/Makefile) uses, not a bare `obj-y`:
#
#     a3-videocodec-y += compat/videocodec/shims/<file>.o
#
# and keep it commented out until the .c exists - an entry pointing at a missing
# source breaks the build.
