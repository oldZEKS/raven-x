# RavenX ↔ X Functional Map

The target: the full X (x.com / X iPhone app) feature surface, native in RavenX, iPhone 16 Pro Max layout (440×956 pt).

Legend: ✅ native · 🟡 partial · ⬜ not yet · 🌐 WebView2 fallback

## Account & Session
- ✅ Import session (Chrome cURL: auth_token, ct0, bearer, query ids)
- ✅ DPAPI-encrypted session storage
- ⬜ Sign out / switch account / multi-account
- ⬜ Account settings & privacy

## Timelines & Feeds
- ✅ Home "For you" / "Following"
- ✅ Threaded post detail + replies
- ✅ Search results timeline
- 🟡 Profile timeline (in progress)
- ⬜ Bookmarks, Likes, Lists, Communities, Topics
- ⬜ Media / Replies tabs on profile

## Posts
- ✅ Read posts, quotes, reposts, long posts (note_tweet), media
- ✅ Like / Unlike
- ✅ Repost / Undo repost
- ✅ Quote
- ✅ Bookmark / Unbookmark
- ✅ Reply
- ✅ Share (open on x.com)
- ✅ Delete own post (Edit / pin pending)
- ⬜ Polls, articles (Notes), voice notes
- ✅ Follow / Unfollow, Mute, Block (Report pending)

## Compose
- ✅ New post / reply / quote
- ✅ Draft save
- ⬜ Media upload (INIT/APPEND/FINALIZE), alt text
- ⬜ Polls, scheduling, thread composer, drafts list

## Search & Explore
- ✅ Live search (SearchTimeline)
- 🟡 Explore topic shortcuts
- 🟡 Search tabs (`Top` / `Latest` / `Media`) native; Trends & People pending

## Notifications
- ✅ Native notifications list (REST)
- ⬜ Tabs (All / Mentions), tap-through to post, unread badge

## Messages (DMs)
- 🌐 WebView2 fallback
- ⬜ Native conversation list, chat, media, reactions

## Grok
- 🌐 WebView2 fallback
- ⬜ Native chat surface

## Profile
- 🟡 View profile (header + tweets)
- ⬜ Edit profile, follow, banner, likes/media tabs, pinned post

## Other X Surfaces
- ✅ Bookmarks screen (instant local cache + live GraphQL sync)
- ⬜ Lists
- ⬜ Communities
- ⬜ Spaces (audio)
- 🟡 Settings sheet (Data Saver, refresh query IDs, sign out); privacy pages pending
- ⬜ Premium / monetization
- ✅ Fullscreen media viewer (photo/video, tap loaded media)

## Local / Platform
- ✅ SQLite WAL cache, cursors, interaction updates
- ✅ Media cache (avatars, blurred previews, rounded photos)
- ✅ Data Saver mode
- ✅ Windows 11 Acrylic window
- ✅ iPhone 16 Pro Max layout (440×956) + iOS-style shell

## Next milestones
1. Profile surface (header + user tweets + navigation from avatars)
2. Media viewer (fullscreen photos/video)
3. Bookmarks screen + native bookmarks timeline
4. Follow / Unfollow + user actions
5. Native Messages (DM list + conversation)
6. Settings sheet (Data Saver, theme, account)
7. Compose media upload
8. Lists, Communities, Spaces
