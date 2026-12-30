################################################################################
#
# innoextract — unpacks Inno Setup installers
#
################################################################################

# The last release, 1.9 from 2020, cannot open installers made with Inno
# Setup 6.3 or later. This commit of 2025-02-06 can, up to 6.4.0.
INNOEXTRACT_VERSION = 6e9e34ed0876014fdb46e684103ef8c3605e382e
INNOEXTRACT_SITE = https://github.com/dscharrer/innoextract/archive
INNOEXTRACT_SOURCE = $(INNOEXTRACT_VERSION).tar.gz
INNOEXTRACT_LICENSE = Zlib
INNOEXTRACT_LICENSE_FILES = LICENSE
INNOEXTRACT_DEPENDENCIES = boost bzip2 xz zlib
INNOEXTRACT_CONF_OPTS = \
	-DBUILD_TESTS=OFF \
	-DSET_OPTIMIZATION_FLAGS=OFF \
	-DUSE_LD=default

$(eval $(cmake-package))
