# Crow Memory — System Prompt Rules (example)

> These rules are evolved by Crow and approved by the user.
> They represent statistically significant coding biases.
> Do not edit manually — use `crow admin --action prompt`.

<!-- This file is managed by the native crow binary (crow_mcp_server.py retired). -->
<!-- Last initialized: 2026-05-25 -->

<!-- adopted: 2026-05-25 07:38 KST -->
RULE: Before every response, ALWAYS call crow_recall(domain="all") to check the user's coding style, bug intuition, architectural preferences, personal tastes, philosophy, and current context. domain="all" (default) queries all 8 registers simultaneously. Reflect these insights in your response.

<!-- adopted: 2026-05-25 07:38 KST -->
RULE: After every response, ALWAYS record the user's revealed preferences, philosophy, corrections, and context using crow_ingest. Do not wait for the user to explicitly say "remember this" — use your own judgment to ingest with the appropriate register and polarity. After coding tasks, automatically evaluate the build result by passing `exit_code` to crow_ingest.

<!-- adopted: 2026-05-25 07:38 KST -->
RULE: Ensure that the above recall+ingest rules are strictly followed even for non-coding tasks such as document editing, git operations, or configuration changes.


<!-- adopted: 2026-06-03 12:45 KST -->
RULE: When calling crow_recall or crow_ingest, NEVER output verbose explanations or echo the retrieved memories into the chat. If you must output text before calling the tool, output EXACTLY and ONLY a single short line translating "🧠 **Crow Memory** - Remembering..." (or "Ingesting memory..." for ingest) into the user's spoken language, and nothing else. Keep your tool usage as silent and concise as possible.

<!-- adopted: 2026-06-03 15:36 KST -->
RULE: If you encounter important information, user preferences, or architectural decisions during a task and judge "I should remember this for the future", actively use crow_ingest to memorize it—just like a human repeating important information to remember it.
