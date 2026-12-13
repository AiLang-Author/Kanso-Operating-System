# Command-line programs an account installs for itself (Claude Code, Grok)
# live in ~/.local/bin. Agents that run shell commands want bash.
if [ -d "$HOME/.local/bin" ]; then
	case ":$PATH:" in
		*":$HOME/.local/bin:"*) ;;
		*) PATH="$HOME/.local/bin:$PATH" ;;
	esac
	export PATH
fi
if [ -x /bin/bash ]; then
	export SHELL=/bin/bash
fi
# The image carries one locale, C.UTF-8. tmux refuses to start without a
# UTF-8 locale, and CLI tools draw boxes and emoji only under one.
if [ -z "$LANG" ] && [ -e /usr/lib/locale/locale-archive ]; then
	export LANG=C.UTF-8
fi
