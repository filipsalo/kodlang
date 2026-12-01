// Starts the Kod language server: `kod lsp`, with the `kod` found on the
// project's PATH (docs/install.md, "Editors"). `kod lsp` builds the server in
// the checkout `kod` belongs to when it is out of date, so the server is
// always the checkout's. Zed's own settings can still name another command:
//   { "lsp": { "kod-lsp": { "binary": { "path": "...", "arguments": [...] } } } }
use zed_extension_api as zed;

struct KodExtension;

impl zed::Extension for KodExtension {
    fn new() -> Self {
        Self
    }

    fn language_server_command(
        &mut self,
        _language_server_id: &zed::LanguageServerId,
        worktree: &zed::Worktree,
    ) -> zed::Result<zed::Command> {
        let kod = worktree.which("kod").ok_or_else(|| {
            "kod is not on PATH: link the checkout's kod there (docs/install.md)".to_string()
        })?;
        Ok(zed::Command {
            command: kod,
            args: vec!["lsp".to_string()],
            env: worktree.shell_env(),
        })
    }
}

zed::register_extension!(KodExtension);
