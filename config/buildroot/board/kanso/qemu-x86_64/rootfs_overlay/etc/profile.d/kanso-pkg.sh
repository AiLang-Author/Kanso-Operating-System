# Store command-line tools. kpac-activate links each one under /pkg/bin.
case ":$PATH:" in
	*":/pkg/bin:"*) ;;
	*) PATH="/pkg/bin:$PATH" ;;
esac
export PATH
