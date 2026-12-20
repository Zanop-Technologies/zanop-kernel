# Contributing to the Project
Thank you for applying to be a Zanop Volunteer Contributors Association member, you can start off by reading this guide first before actually creating code/files in the project.

## Folder Layout (Kernel)
- `src/` — Main folder where the code lives, boots, and how everything is structured.
- `tools/` — Miscellaneous code for compiling the kernel or for github actions.
- `tests/` — Code that is used for testing the OS.
- `build/` — Stuff that is used for building, do not delete `build/misc` or exclude it in `.gitignore`.
- `LICENSES/` — Collection of licenses.

## Where You Can Start (Kernel)
You can start contributing on easy parts (such as: creating tools in `tools/`, testing) of the kernel before moving on to the actual low level parts with Assembly, C, and C++.

## PR Structuring
To structure your PR (Pull Requests), you must follow this template:

```plaintext
# PR No. [Your First PR/How Many PRs you submitted]
**Description:** [Description of the pull reuqest.]

## What is new
[Document the changes that have been added to the kernel]

## Commit Reference
[Reference your commits]

## Authors
[How many authors there are and the link to their specific commits]
```

## Commit Messages
- `[AI-ASSISTED]: ` — A commit that was assisted by an AI Agent (e.g.: GLM 5.3), must be applied before your commit message
- `feat:` — Commits that have important features
- `fix:` — Commits that fixed a bug
- `chore:` — Commits that are chores? <!-- PLEASE CORRECT ME IF THIS IS WRONG. -->
- `del:` — Commits that have deleted a file
- `auto:` — Automated commits
- `upd:` — Commits with an update
- `add:` — New files