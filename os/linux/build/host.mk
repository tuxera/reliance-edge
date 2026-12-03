B_OBJEXT ?= to

P_CFLAGS +=-Werror
P_CFLAGS += -D_FILE_OFFSET_BITS=64 -D_XOPEN_SOURCE=500 -D_POSIX_C_SOURCE=200809

# Don't build edge-u by default since it relies on libfuse, but do build edge-u
# if "make all" is explicitly run.
.PHONY: default
default: redfmt redimgbld

.PHONY: all
all: default edge-u

# The major version of libfuse which edge-u is built with: 3 or 2.  libfuse 3 is
# the default.  libfuse 2 is deprecated and has been removed from some Linux
# distributions, but can still be used on systems which lack libfuse 3:
#
#     make edge-u B_FUSE_VERSION=2
#
# As with other changes to the build flags, run "make clean" before building
# with a different B_FUSE_VERSION.
B_FUSE_VERSION ?= 3

ifeq ($(B_FUSE_VERSION),3)
# No FUSE_USE_VERSION: fuse.c defaults to libfuse 3 on Linux.
REDFUSECFLAGS=
REDFUSELIBS=-lfuse3
else ifeq ($(B_FUSE_VERSION),2)
REDFUSECFLAGS=-DFUSE_USE_VERSION=26
REDFUSELIBS=-lfuse
else
$(error "B_FUSE_VERSION not valid: must be 3 or 2.")
endif

# The redconf.h for the tools #includes the redconf.h from the parent project
# to inherit its settings, so add it as a dependency.
REDPROJHDR=$(P_CONFDIR)/redconf.h

include $(P_BASEDIR)/build/hostos.mk
include $(P_BASEDIR)/build/toolset.mk
include $(P_BASEDIR)/build/reliance.mk

INCLUDES=$(REDDRIVINC)

# FUSE driver reimplements the UID/GID OS service in fuse.c.
REDFUSEDRIVOBJ := $(subst $(P_BASEDIR)/os/$(P_OS)/services/osuidgid.$(B_OBJEXT),,$(REDDRIVOBJ))

# The object file for fuse.c is named after the libfuse version (e.g., fuse3.to)
# so that it is never linked with the wrong libfuse.  That must be avoided: the
# two versions have incompatible ABIs but share some symbol names, so linking
# with the wrong one can succeed and yield a driver which invokes the wrong file
# system operations.  Since the object file isn't named after its source file,
# it has its own rule below rather than using the toolset's pattern rule.
REDFUSEOBJ=$(P_BASEDIR)/tools/fuse$(B_FUSE_VERSION).$(B_OBJEXT)

TOOLHDR=\
	$(P_BASEDIR)/include/redtools.h
IMGBLDOBJ=\
	$(P_BASEDIR)/tools/imgbld/ibfse.$(B_OBJEXT) \
	$(P_BASEDIR)/tools/imgbld/ibposix.$(B_OBJEXT) \
	$(P_BASEDIR)/tools/imgbld/imgbld.$(B_OBJEXT) \
	$(P_BASEDIR)/os/$(P_OS)/tools/imgbldlinux.$(B_OBJEXT) \
	$(P_BASEDIR)/os/$(P_OS)/tools/imgbld_main.$(B_OBJEXT)
REDPROJOBJ=\
	$(IMGBLDOBJ) \
	$(P_BASEDIR)/os/$(P_OS)/tools/$(REDTOOLPREFIX)chk.$(B_OBJEXT) \
	$(P_BASEDIR)/os/$(P_OS)/tools/$(REDTOOLPREFIX)fmt.$(B_OBJEXT)

$(P_BASEDIR)/tools/imgbld/ibcommon.$(B_OBJEXT):		$(P_BASEDIR)/tools/imgbld/ibcommon.c $(REDHDR) $(TOOLHDR)
$(P_BASEDIR)/tools/imgbld/ibfse.$(B_OBJEXT):		$(P_BASEDIR)/tools/imgbld/ibfse.c $(REDHDR) $(TOOLHDR)
$(P_BASEDIR)/tools/imgbld/ibposix.$(B_OBJEXT):		$(P_BASEDIR)/tools/imgbld/ibposix.c $(REDHDR) $(TOOLHDR)
$(P_BASEDIR)/tools/imgbld.$(B_OBJEXT):			$(P_BASEDIR)/tools/imgbld/imgbld.c $(REDHDR) $(TOOLHDR)
$(P_BASEDIR)/os/$(P_OS)/tools/imgbldlinux.$(B_OBJEXT):	$(P_BASEDIR)/os/$(P_OS)/tools/imgbldlinux.c $(REDHDR) $(TOOLHDR)
$(P_BASEDIR)/os/$(P_OS)/tools/imgbld_main.$(B_OBJEXT):	$(P_BASEDIR)/os/$(P_OS)/tools/imgbld_main.c $(REDHDR) $(TOOLHDR)
$(REDFUSEOBJ):						$(P_BASEDIR)/tools/fuse.c $(REDHDR)
	$(B_CC) $(B_CFLAGS) $(INCLUDES) $(REDFUSECFLAGS) -x c -c $< -o $@

# The redconf.c for the tools #includes the redconf.c from the parent project
# to inherit its settings, so add it as a dependency.
$(P_PROJDIR)/redconf.$(B_OBJEXT):	$(P_CONFDIR)/redconf.c


redfmt: $(P_BASEDIR)/os/$(P_OS)/tools/$(REDTOOLPREFIX)fmt.$(B_OBJEXT) $(REDDRIVOBJ) $(REDTOOLOBJ)
	$(B_LDCMD)

redimgbld: $(IMGBLDOBJ) $(REDDRIVOBJ) $(REDTOOLOBJ)
	$(B_LDCMD)

edge-u: $(REDFUSEOBJ) $(REDTOOLOBJ) $(REDFUSEDRIVOBJ)
	$(B_CC) $^ $(LDFLAGS) $(REDFUSELIBS) -o $@

# redfuse was renamed to edge-u but retain the redfuse target for backward
# compatibility.
redfuse: edge-u
	mv $^ $@

.PHONY: clean
clean:
	$(B_DEL) $(REDDRIVOBJ) $(REDTOOLOBJ) $(REDPROJOBJ)
	$(B_DEL) $(P_BASEDIR)/os/$(P_OS)/tools/*.$(B_OBJEXT)
	$(B_DEL) $(P_BASEDIR)/tools/*.$(B_OBJEXT)
	$(B_DEL) edge-u redfmt redfuse redimgbld
