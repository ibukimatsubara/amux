# Obvious program stuff.
bin_PROGRAMS = tmux
CLEANFILES = src/tmux.1.mdoc src/tmux.1.man src/cmd-parse.c

# Distribution tarball options.
EXTRA_DIST = \
	CHANGES README COPYING LICENSE example_tmux.conf \
	src/osdep-*.c src/mdoc2man.awk src/tmux.1
dist_EXTRA_tmux_SOURCES = src/compat/*.[ch]

# Preprocessor flags.
AM_CPPFLAGS += -I$(srcdir)/src @XOPEN_DEFINES@ \
	-DTMUX_VERSION='"@VERSION@"' \
	-DAMUX_VERSION='"@AMUX_VERSION@"' \
	-DTMUX_CONF='"$(sysconfdir)/amux.conf:~/.amux.conf:$$XDG_CONFIG_HOME/amux/amux.conf:~/.config/amux/amux.conf"' \
	-DTMUX_LOCK_CMD='"@DEFAULT_LOCK_CMD@"' \
	-DTMUX_TERM='"@DEFAULT_TERM@"' \
	-DTMUX_MOUSE=1
if HAVE_TMUX_SOCK
AM_CPPFLAGS += -DTMUX_SOCK='"@TMUX_SOCK@"'
endif

# Additional object files.
LDADD = $(LIBOBJS)

# Set flags for gcc.
if IS_GCC
AM_CFLAGS += -std=gnu99
if IS_OPTIMIZED
AM_CFLAGS += -O2
else
AM_CFLAGS += -O0
endif
if IS_DEBUG
AM_CFLAGS += -g3 -ggdb
AM_CFLAGS += -Wno-long-long -Wall -W -Wformat=2 -Wno-use-after-free
AM_CFLAGS += -Wmissing-prototypes -Wstrict-prototypes -Wmissing-declarations
AM_CFLAGS += -Wwrite-strings -Wshadow -Wpointer-arith -Wsign-compare
AM_CFLAGS += -Wundef -Wbad-function-cast -Winline -Wno-cast-align
AM_CFLAGS += -Wdeclaration-after-statement -Wno-pointer-sign -Wno-attributes
AM_CFLAGS += -Wno-unused-result -Wno-format-y2k -Wno-unknown-warning-option
AM_CFLAGS += -Wno-maybe-uninitialized
if IS_DARWIN
AM_CFLAGS += -Wno-deprecated-declarations -Wno-macro-redefined
endif
AM_CPPFLAGS += -DDEBUG
endif
AM_CPPFLAGS += -iquote$(srcdir)/src
if IS_ASAN
AM_CPPFLAGS += -DASAN
AM_CFLAGS += -fsanitize=address -fno-omit-frame-pointer
AM_LDFLAGS += -fsanitize=address
endif
endif

# Set flags for Solaris.
if IS_SUNOS
if IS_GCC
AM_CPPFLAGS += -D_XPG6
else
AM_CPPFLAGS += -D_XPG4_2
endif
endif

# Set flags for Sun CC.
if IS_SUNCC
AM_CFLAGS += -erroff=E_EMPTY_DECLARATION
endif

# Set _LINUX_SOURCE_COMPAT for AIX for malloc(0).
if IS_AIX
AM_CPPFLAGS += -D_LINUX_SOURCE_COMPAT=1
endif

# Set flags for NetBSD.
if IS_NETBSD
AM_CPPFLAGS += -D_OPENBSD_SOURCE
endif

# Set flags for Haiku.
if IS_HAIKU
AM_CPPFLAGS += -D_BSD_SOURCE
endif

# Set flags for Cygwin.
if IS_CYGWIN
AM_CPPFLAGS += -DTMUX_SOCK_PERM=0
endif

# List of sources.
dist_tmux_SOURCES = \
	src/alerts.c \
	src/amux-dialog.c \
	src/api.c \
	src/arguments.c \
	src/attributes.c \
	src/cfg.c \
	src/client.c \
	src/cmd-attach-session.c \
	src/cmd-bind-key.c \
	src/cmd-break-pane.c \
	src/cmd-capture-pane.c \
	src/cmd-choose-tree.c \
	src/cmd-command-prompt.c \
	src/cmd-confirm-before.c \
	src/cmd-copy-mode.c \
	src/cmd-detach-client.c \
	src/cmd-display-menu.c \
	src/cmd-display-message.c \
	src/cmd-find-window.c \
	src/cmd-find.c \
	src/cmd-if-shell.c \
	src/cmd-join-pane.c \
	src/cmd-kill-pane.c \
	src/cmd-kill-server.c \
	src/cmd-kill-session.c \
	src/cmd-kill-window.c \
	src/cmd-list-buffers.c \
	src/cmd-list-clients.c \
	src/cmd-list-commands.c \
	src/cmd-list-keys.c \
	src/cmd-list-panes.c \
	src/cmd-list-sessions.c \
	src/cmd-list-windows.c \
	src/cmd-load-buffer.c \
	src/cmd-lock-server.c \
	src/cmd-move-window.c \
	src/cmd-new-session.c \
	src/cmd-new-window.c \
	src/cmd-parse.y \
	src/cmd-paste-buffer.c \
	src/cmd-pipe-pane.c \
	src/cmd-project.c \
	src/cmd-queue.c \
	src/cmd-refresh-client.c \
	src/cmd-reload-settings.c \
	src/cmd-rename-session.c \
	src/cmd-rename-window.c \
	src/cmd-resize-pane.c \
	src/cmd-resize-window.c \
	src/cmd-respawn-pane.c \
	src/cmd-respawn-window.c \
	src/cmd-rotate-window.c \
	src/cmd-run-shell.c \
	src/cmd-save-buffer.c \
	src/cmd-select-layout.c \
	src/cmd-select-pane.c \
	src/cmd-select-window.c \
	src/cmd-send-keys.c \
	src/cmd-server-access.c \
	src/cmd-set-buffer.c \
	src/cmd-set-environment.c \
	src/cmd-set-option.c \
	src/cmd-show-environment.c \
	src/cmd-show-messages.c \
	src/cmd-show-options.c \
	src/cmd-show-prompt-history.c \
	src/cmd-source-file.c \
	src/cmd-split-window.c \
	src/cmd-swap-pane.c \
	src/cmd-swap-window.c \
	src/cmd-switch-client.c \
	src/cmd-unbind-key.c \
	src/cmd-wait-for.c \
	src/cmd.c \
	src/colour.c \
	src/compat.h \
	src/control-notify.c \
	src/control.c \
	src/environ.c \
	src/events-payload.c \
	src/events.c \
	src/file.c \
	src/format-draw.c \
	src/format.c \
	src/fuzzy.c \
	src/github.c \
	src/grid-reader.c \
	src/grid-view.c \
	src/grid.c \
	src/hooks.c \
	src/hyperlinks.c \
	src/input-keys.c \
	src/input.c \
	src/job.c \
	src/json.c \
	src/key-bindings.c \
	src/key-string.c \
	src/layout-custom.c \
	src/layout-set.c \
	src/layout.c \
	src/log.c \
	src/menu.c \
	src/mode-tree.c \
	src/monitor.c \
	src/names.c \
	src/options-table.c \
	src/options.c \
	src/paste.c \
	src/proc.c \
	src/prompt-history.c \
	src/prompt.c \
	src/regsub.c \
	src/resize.c \
	src/schedule.c \
	src/screen-redraw.c \
	src/screen-write.c \
	src/screen.c \
	src/server-acl.c \
	src/server-client.c \
	src/server-fn.c \
	src/server.c \
	src/session.c \
	src/sort.c \
	src/spawn.c \
	src/status.c \
	src/style.c \
	src/tmux-protocol.h \
	src/tmux.c \
	src/tmux-image.h \
	src/tmux.h \
	src/todo-agent.c \
	src/todo-api.c \
	src/todo-dialog.c \
	src/todo-draw.c \
	src/todo-i18n.c \
	src/todo-onboarding.c \
	src/todo-project.c \
	src/todo-settings.c \
	src/todo-usage.c \
	src/todo.c \
	src/todo.h \
	src/tty-acs.c \
	src/tty-draw.c \
	src/tty-features.c \
	src/tty-keys.c \
	src/tty-term.c \
	src/tty.c \
	src/utf8-combined.c \
	src/utf8.c \
	src/window-border.c \
	src/window-buffer.c \
	src/window-client.c \
	src/window-clock.c \
	src/window-copy.c \
	src/window-customize.c \
	src/window-panes.c \
	src/window-switch.c \
	src/window-tree.c \
	src/window-visible.c \
	src/window.c \
	src/xmalloc.c \
	src/xmalloc.h
nodist_tmux_SOURCES = src/osdep-@PLATFORM@.c

# Add compat file for forkpty.
if NEED_FORKPTY
nodist_tmux_SOURCES += src/compat/forkpty-@PLATFORM@.c
endif

# Add compat file for Linux session keyrings.
if HAVE_KEYCTL
nodist_tmux_SOURCES += src/compat/keyring-linux.c
endif

# Add compat file for systemd.
if HAVE_SYSTEMD
nodist_tmux_SOURCES += src/compat/systemd.c
endif

# Add compat file for utf8proc.
if HAVE_UTF8PROC
nodist_tmux_SOURCES += src/compat/utf8proc.c
endif

# Enable image support.
if ENABLE_IMAGES
dist_tmux_SOURCES += \
	src/image.c \
	src/image-decode.c \
	src/image-grid.c \
	src/image-sixel.c \
	src/image-kitty.c \
	src/image-fallback.c
endif

# Add bits for fuzzing if enabled.
if NEED_FUZZING
check_PROGRAMS = \
	fuzz/input-fuzzer \
	fuzz/cmd-parse-fuzzer \
	fuzz/format-fuzzer \
	fuzz/style-fuzzer \
	fuzz/layout-fuzzer \
	fuzz/json-fuzzer \
	fuzz/imsg-frame-fuzzer \
	fuzz/modes-tree-fuzzer \
	fuzz/session-cmds-fuzzer \
	fuzz/copy-mode-fuzzer
fuzz_input_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_input_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_cmd_parse_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_cmd_parse_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_format_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_format_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_style_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_style_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_layout_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_layout_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_json_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_json_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_imsg_frame_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_imsg_frame_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_modes_tree_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_modes_tree_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_session_cmds_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_session_cmds_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
fuzz_copy_mode_fuzzer_LDFLAGS = $(FUZZING_LIBS)
fuzz_copy_mode_fuzzer_LDADD = $(LDADD) $(tmux_OBJECTS)
endif

# Install tmux.1 in the right format.
install-exec-hook:
	prog="`echo tmux | sed '$(transform)'`"; \
	man_sed="s|@SYSCONFDIR@|$(sysconfdir)|g; s|\$$ tmux |\$$ $$prog |g; s|\.tmux\.conf|.$$prog.conf|g"; \
	if test x@MANFORMAT@ = xmdoc; then \
		sed -e "$$man_sed" $(srcdir)/src/tmux.1 \
			>$(srcdir)/src/tmux.1.mdoc; \
	else \
		sed -e "$$man_sed" $(srcdir)/src/tmux.1| \
			$(AWK) -f $(srcdir)/src/mdoc2man.awk >$(srcdir)/src/tmux.1.man; \
	fi; \
	$(mkdir_p) $(DESTDIR)$(mandir)/man1; \
	$(INSTALL_DATA) $(srcdir)/src/tmux.1.@MANFORMAT@ \
		$(DESTDIR)$(mandir)/man1/$$prog.1

# And uninstall it.
uninstall-hook:
	prog="`echo tmux | sed '$(transform)'`"; \
	rm -f $(DESTDIR)$(mandir)/man1/$$prog.1
