################################################################################
#
# kanso-rust
#
# Buildroot 2024.02 builds host-rustc (1.74.1) and a target libstd for
# cross-compiling Rust programs. It does not install rustc on the target.
# Firefox 153.5.1 wants rustc 1.90.0. The official
# x86_64-unknown-linux-gnu tarball of 1.90.0 has no
# GNU_PROPERTY_X86_ISA_1_NEEDED note above the x86-64 baseline, and
# rustc --version runs on SSE2. libLLVM.so.20.1-rust-1.90.0-stable is
# not the BOLTed 1.74.1 library: its .text file offset already matches
# the executable PT_LOAD, so fix-llvm-init.py finds no shift and
# leaves it alone. The 1.90 package also ships an ld script named
# libLLVM-20-rust-1.90.0-stable.so; the fixer skips non-ELF files.
# Wrappers force -C target-cpu=x86-64 so programs it compiles stay on
# that baseline too.
#
################################################################################

KANSO_RUST_VERSION = 1.90.0
KANSO_RUST_SOURCE = rust-$(KANSO_RUST_VERSION)-x86_64-unknown-linux-gnu.tar.gz
KANSO_RUST_SITE = https://static.rust-lang.org/dist
KANSO_RUST_LICENSE = Apache-2.0 or MIT
KANSO_RUST_LICENSE_FILES = COPYRIGHT LICENSE-APACHE LICENSE-MIT

define KANSO_RUST_INSTALL_TARGET_CMDS
	cd $(@D) && ./install.sh \
		--prefix=/usr \
		--destdir=$(TARGET_DIR) \
		--disable-ldconfig \
		--components=rustc,cargo,rust-std-x86_64-unknown-linux-gnu
	rm -rf $(TARGET_DIR)/usr/share/doc/rust $(TARGET_DIR)/usr/lib/rustlib/src
	python3 $(KANSO_RUST_PKGDIR)fix-llvm-init.py $(TARGET_DIR)/usr/lib
endef

$(eval $(generic-package))
