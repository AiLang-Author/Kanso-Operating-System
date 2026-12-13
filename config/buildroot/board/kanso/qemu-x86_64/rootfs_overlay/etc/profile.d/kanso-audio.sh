# Each account has its own runtime folder; Init makes /run/user/<uid>.
export XDG_RUNTIME_DIR=/run/user/$(id -u)
