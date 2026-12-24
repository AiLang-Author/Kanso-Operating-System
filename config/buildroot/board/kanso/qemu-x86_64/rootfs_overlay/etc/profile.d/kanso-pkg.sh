# Store command-line tools. kpac-activate links each one under /pkg/bin.
# A fetched CLI package links /usr/lib/kanso/cli-bin/<command> at kpac-cli.
case ":$PATH:" in
	*":/pkg/bin:"*) ;;
	*) PATH="/pkg/bin:$PATH" ;;
esac
case ":$PATH:" in
	*":/usr/lib/kanso/cli-bin:"*) ;;
	*) PATH="/usr/lib/kanso/cli-bin:$PATH" ;;
esac

# Self-installed tools. The marker is the file `kanso-tools on` leaves.
# These three directories are links onto ext4 while that switch is on.
# Programs there run outside FileTree's permissions.
_kanso_tools=${KANSO_TOOLS_DIR:-/data/kanso/tools}/$(id -un 2>/dev/null)
if [ -f "$_kanso_tools" ] && [ ! -L "$_kanso_tools" ] \
	&& [ "$(stat -c %u "$_kanso_tools" 2>/dev/null)" = "${KANSO_TOOLS_OWNER:-0}" ]; then
	# Reverse order: each prepend leaves ~/.local/bin first.
	for _kanso_dir in "$HOME/go/bin" "$HOME/.cargo/bin" "$HOME/.local/bin"; do
		case ":$PATH:" in
			*":$_kanso_dir:"*) ;;
			*) PATH="$_kanso_dir:$PATH" ;;
		esac
	done
	unset _kanso_dir
fi
unset _kanso_tools
export PATH
