# Credits and third-party notices

Vexar DiscordPort VI is a fork of [LeonidaCord](https://github.com/itzdaimy/LeonidaCord) by Daimy. The original code and documentation are available under the [MIT License](LICENSE), Copyright (c) 2026 Daimy.

Changes in this fork:

- Project, files, and messages renamed from LeonidaCord to Vexar DiscordPort VI.
- Process watcher extended to follow MiniXS (`MiniXS.exe`), VODKA (`vodka.exe`), LarpCity (`larp.exe`), and VIctory Bogdy (`victory-amd.exe`) at the same time, matched by process name.
- Automatic fallback from the official Grand Theft Auto VI Discord application to the cover application when the official app returns a non-transient error.
- Simplified repository layout and build files.

| Component | How this project uses it |
| --- | --- |
| [LeonidaCord](https://github.com/itzdaimy/LeonidaCord) by Daimy | Origin of the Discord IPC implementation, session lifecycle, configuration format, VISE add-on code, and the cover Discord application (`1580938487501168728`) with its `cover` and `cover2` artwork keys. |
| [VISE](https://github.com/letilav0/VISE) | Optional gameplay-text add-on builds against the VISE SDK and uses its region boundaries. |
| [Discord](https://discord.com/) | The companion communicates with the installed desktop client over local IPC. The official Grand Theft Auto VI application ID is used for the game card. |
| [MiniXS](https://github.com/Androtim/MiniXS), [VODKA](https://git.gtahub.st/skuza/vodka), [LarpCity](https://github.com/larpcity/larp), [VIctory Bogdy](https://git.victorybogdy.com/victory-bogdy/victory-bogdy) | Supported game ports. This project watches their game processes and includes no code or files from them. |

`cover` and `cover2` are artwork keys on the cover Discord application. Project artwork and third-party marks remain subject to their respective rights.
