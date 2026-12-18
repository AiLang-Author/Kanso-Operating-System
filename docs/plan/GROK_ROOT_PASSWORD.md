# Brief: root's password follows the admin's

The owner decided: admin and root are the same person, so root's
password is always the admin account's password. Today root's line in
`/etc/shadow` is empty (`root::`), and the serial console (ttyS0) gives
a root shell with no password, even after the admin changes theirs.

## Why the hash cannot be copied

The database stores bcrypt (`crypt($2, gen_salt('bf', 12))`, `$2a$`).
The image's glibc libcrypt (no libxcrypt) and busybox `login` accept
`$1$`, `$5$` and `$6$`, not bcrypt. So root's hash is made from the
**plain password at the moment it is set**, as SHA-256 crypt (`$5$`).
AILang's `Library.Crypto` has `Crypto.SHA256`, and `$5$` is built on it.

## The work, one commit each

1. **First boot.** In the defconfig, set `BR2_TARGET_GENERIC_ROOT_PASSWD`
   to the seed admin's password (`password`, `VFS_Schema.ailang`) and
   `BR2_TARGET_GENERIC_PASSWD_SHA256=y`. Buildroot hashes it at build
   time. Check the image's `/etc/shadow` root line starts with `$5$`.
2. **`ShaCrypt.ailang`** (in `src/kanso/init`): `ShaCrypt_Make(password)`
   returns `$5$rounds=5000$<16 salt chars>$<43 chars>`.
   - Follow Drepper's SHA-crypt spec exactly, including the byte
     reordering and the custom base64.
   - Take 12 salt bytes from `getrandom`, mapped to `./0-9A-Za-z`.
   - Write a host test with the spec's published `$5$` test vectors,
     including `rounds=5000` and a long salt. Also check against
     `python3 -c 'import crypt'`, or `mkpasswd -m sha256crypt -S <salt>`
     on the host.
   - Wipe the password buffer after hashing.
3. **`Shadow_SetRoot(hash)`**:
   - Rewrite only root's line in `/etc/shadow` and keep every other line.
   - Write to `/etc/shadow.kanso-new` (mode 0600, root), `fsync`, then
     `rename`. Never leave a partly written file.
4. **Call it when the admin's password is set,** in the same request,
   after the database update succeeds:
   - `kanso-accounts`, when the target account `is_admin`: the admin
     changing their own password ("own"), or any command that sets an
     admin's password;
   - Setup, when the owner's admin account is created and the seed
     `admin` is retired (`Setup.ailang`, around the
     `crypt('retired' ...)` lines).

   If the database update fails, root's line stays as it was. If the
   shadow write fails, log it and report the change as failed.
5. **No other source of truth.** Root is never changed except through
   these paths. Do not store the plain password and do not log it.

## Check (QEMU, signed in)

- A fresh image: on the serial console, `root` / `password` works and an
  empty password does not.
- Finish setup with a new owner and password: root takes that password
  and the old one stops working.
- Change the admin's password in the Users window: root follows. A
  non-admin's password change leaves root alone.
- `/etc/shadow` stays mode 0600, other lines unchanged, no
  `shadow.kanso-new` left behind.
- Boot line `[INIT] access OK` unchanged.

## Rules

- Build with `src/kanso/init/ailangc.sh` and AILang cf417014 or later.
- Test in QEMU, signed in, and reboot once before it goes near the PC.
- Commit and push each step to main when it passes.
- Do not build or run the GPU programs in AILang `dev/compiler-regression`.
