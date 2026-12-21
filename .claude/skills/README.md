# Gh0st app skills

Notes that teach an AI assistant how to make apps for the M5Stack
CardputerZero. Apps made with them work on M5's own system and on
Gh0st OS, and stay light on memory and battery.

There are three:

- **gh0st-app** makes a new app.
- **gh0st-app-port** fixes an app you already have.
- **gh0st-app-audit** checks an app and tells you what to fix.

## 1. Download

Download
[gh0st-app-skills.zip](https://github.com/therezor/CardPuterZeroOS/releases/latest/download/gh0st-app-skills.zip)
and unzip it. You get a folder named `skills`.

## 2. Set up

**Claude Code.** Open Claude Code in your app's folder and type:

> Install the Gh0st app skills from
> https://github.com/therezor/CardPuterZeroOS/releases/latest/download/gh0st-app-skills.zip
> into this project.

Or do it yourself: in your app's folder, make a folder named `.claude`
and move the `skills` folder into it. To use them in every project, put
`skills` in the `.claude` folder in your home folder instead. On a Mac,
Finder hides names that start with a dot: press Cmd+Shift+. to show them.

**Other AI assistants** (Codex, Cursor and others). Move the `skills`
folder into your app's folder. Then add these lines to the file your
assistant reads for instructions, usually `AGENTS.md`:

> Before you work on this app, read skills/gh0st-app/SKILL.md and follow it.
> To fix an existing app, read skills/gh0st-app-port/SKILL.md.
> To check an app, read skills/gh0st-app-audit/SKILL.md.

An app made from one of the starters already has an `AGENTS.md` that
says this.

## 3. Use

Ask in your own words. For example:

- "Make a timer app for the CardputerZero."
- "My app works on M5's system but freezes on Gh0st OS. Fix it."
- "Check my app before I send it to the Store."

The assistant asks about anything it can't tell from your request, then
follows the rules.

## Check an app yourself

You need Python 3. Open a terminal in your app's folder and type (on
Windows, `py` instead of `python3`):

```
python3 .claude/skills/gh0st-app/tools/gh0st-app-check .
```

If you put `skills` straight into your app's folder, leave out
`.claude/`.

You can give it your app's folder or its `.deb` file. It ends with
"Pass" when it found no errors. Each `ERROR` line says what is wrong and
how to fix it: fix every one before you share the app. Read each `WARN`
line too.

## Update

Download the zip again and replace the `skills` folder.
