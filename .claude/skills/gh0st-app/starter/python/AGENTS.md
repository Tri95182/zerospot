# Notes for AI agents

This is a CardputerZero app, made from the `gh0st-app` skill's
Python on SDK v1 starter. It must run on M5's stock firmware and on Gh0st OS.

Before any change, read `<skills>/gh0st-app/SKILL.md` and follow it.
`<skills>` is the folder the skills sit in: `skills`, `.claude/skills`,
or where the user put them. To bring old code into line, read
`<skills>/gh0st-app-port/SKILL.md`; to review the app,
`<skills>/gh0st-app-audit/SKILL.md`.

- Ask the user what is theirs to decide: the app's name, keys, maintainer,
  licence, permissions. Don't invent them.
- Every package the app runs, links or reads a file from goes in
  `Depends:` in `DEBIAN/control`. Only Debian's Essential packages may be
  assumed.
- No sudo, no root, no service that starts at boot.
- Run on a PC: `printf 'down\nenter\nwait 300\n' | python3 app.py --sim frames`,
  with the SDK in `vendor/` (`README.md`).
- Build: `GH0ST_SDK=<kit> ./build-deb.sh`. Every file in this folder
  goes into the app: keep notes, venvs and test output elsewhere.

Then check the folder and the `.deb`, and fix every error:

```sh
python3 <skills>/gh0st-app/tools/gh0st-app-check . <package>_<version>_<arch>.deb
```
