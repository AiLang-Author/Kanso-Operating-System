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
