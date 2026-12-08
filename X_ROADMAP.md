# RavenX Roadmap — full X surface, native

Target: every X surface native in RavenX, iPhone 16 Pro Max layout (440×956 pt), Windows 11.

Effort key: S ≈ 1 session · M ≈ 2–4 sessions · L ≈ 1–2 weeks · XL ≈ 2+ weeks (one agent, build + manual verification included)

## Phase 0 — Foundations (current)
| Item | Status | Effort |
| :--- | :--- | :--- |
| iPhone 16 Pro Max shell (440×956, iOS theme, tab bar, FAB) | ✅ done | S |
| Full functional map (`X_FEATURE_MAP.md`) | ✅ done | S |
| Profile surface: header + user tweets + navigation | 🟡 in progress | M |
| Repair GraphQL operation discovery for the new `x-web` chunked bundles | 🟡 partial (new format parsed; remaining ops need cURL import) | M |
| Bounded media job queue (avoid 80+ concurrent avatar/preview jobs) | ✅ done | S |
| Feed rendering optimization (incremental append, no full rebuild) | ✅ done | M |

## Phase 1 — Social graph
| Item | Effort |
| :--- | :--- |
| Follow / Unfollow (mutation + button state) | ✅ done |
| Mute, Block user (Report pending) | ✅ done |
| Profile tabs: Posts / Replies / Media / Likes | L |
| Edit profile (name, bio, avatar) | L |
| Notifications: tabs (All / Mentions), tap-through, unread badge | M |

## Phase 2 — Media
| Item | Effort |
| :--- | :--- |
| Fullscreen photo viewer (pinch/zoom, swipe between images) | M |
| Video player page + GIFs (controls already inline) | M |
| Compose media upload (INIT/APPEND/FINALIZE + alt text) | L |
| Polls (render + vote) | M |

## Phase 3 — Discovery
| Item | Effort |
| :--- | :--- |
| Search tabs (Top / Latest / People / Media) + advanced filters | M |
| Explore trends + Who to follow | M |
| Bookmarks screen | ✅ done |
| Lists (create, members, timeline) | L |
| Communities | L |
| Spaces (audio) | XL |

## Phase 4 — Messages
| Item | Effort |
| :--- | :--- |
| Native DM conversation list | L |
| Chat view: messages, media, reactions, typing | XL |
| Grok native chat | L |

## Phase 5 — Account & settings
| Item | Effort |
| :--- | :--- |
| Settings sheet (Data Saver, theme, media) | S |
| Multi-account + sign out | M |
| Privacy / notification preferences | M |

## Phase 6 — Polish & performance
| Item | Effort |
| :--- | :--- |
| Virtualized feed (only visible cards mounted) | L |
| Media pipeline: dedicated bounded pool, cancel stale jobs, LRU texture & disk cache | ✅ done |
| Incremental timeline rendering | ✅ done |
| Cold-start: cached profile/notification pages | M |
| Keyboard shortcuts + accessibility | M |

## Is it parallelizable with agents?
Yes, partially:
- **Good agent tasks (isolated):** new self-contained modules (`src/profile.c`, `src/dm.c`, `src/media_viewer.c`), Raven research (docs/examples), SVG icon generation, GraphQL schema research, test harnesses.
- **Bad agent tasks (shared hot files):** anything touching `main.c` / `graphql.c` / `ui/main.xml` concurrently — merge conflicts and no shared build state.
- **Recommended setup:** one integrating agent (the main session) plus 1–2 subagents in separate worktrees for isolated modules, merged one at a time. Agents do not replace the bottleneck: each surface still needs a build + a real login to verify.

## Long pole
Native Messages (XL) and Spaces (XL). Everything before them is incremental and shippable.
