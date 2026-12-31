# Axon for Grok Build, Cursor and VS Code

For [Axon](https://xo.run) files, which end in `.xo`:

- **Colors**, also for code blocks marked `axon` or `xo` in Markdown.
- **Errors while you type**, the same as `xo check` finds.
- **Types**: point at a name to see what it is, and the comment above it.
- **Go to definition**, also in other files and in the standard library.
- **Formatting**, as `xo fmt` does. To do it on each save, set `editor.formatOnSave`.

All but the colors need the `xo` command. If it is not on your `PATH`, set `axon.path` to where
it is, such as `~/axon/build/xo`. After an update of `xo`, run **Axon: Restart Language Server**.
Nothing of your program runs while you edit.
