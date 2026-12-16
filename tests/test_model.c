// test_model.c - Discord's JSON into servers, channels and messages (discord/model.c). All of it made up.
#include <stdlib.h>
#include "dc.h"
#include "t.h"

#define N(s) s, strlen(s)

// A server (id 100) where I (user 7, role 200) may see and write by default
static const char CHANNELS[] = "["
    "{\"id\":\"10\",\"type\":4,\"name\":\"Info\",\"position\":0,\"permission_overwrites\":[]},"
    "{\"id\":\"20\",\"type\":4,\"name\":\"Empty\",\"position\":1},"
    "{\"id\":\"11\",\"type\":0,\"name\":\"rules\",\"position\":0,\"parent_id\":\"10\",\"last_message_id\":\"900\","
        "\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"2048\"}]},"
    "{\"id\":\"12\",\"type\":0,\"name\":\"general\",\"position\":1,\"parent_id\":null,\"topic\":\"chat [here] {ok}\"},"
    "{\"id\":\"13\",\"type\":0,\"name\":\"secret\",\"position\":1,\"parent_id\":\"10\","
        "\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"1024\"},{\"id\":\"201\",\"type\":0,\"allow\":\"1024\",\"deny\":\"0\"}]},"
    "{\"id\":\"14\",\"type\":0,\"name\":\"mods\",\"position\":2,\"parent_id\":\"10\","
        "\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"1024\"},{\"id\":\"200\",\"type\":0,\"allow\":\"1024\",\"deny\":\"0\"}]},"
    "{\"id\":\"15\",\"type\":0,\"name\":\"private\",\"position\":0,"
        "\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"1024\"},{\"id\":\"7\",\"type\":1,\"allow\":\"1024\",\"deny\":\"2048\"}]},"
    "{\"id\":\"16\",\"type\":2,\"name\":\"Voice\",\"position\":0,\"parent_id\":\"10\"},"
    "{\"id\":\"17\",\"type\":5,\"name\":\"news~y~\",\"position\":3,\"parent_id\":\"10\"},"
    "{\"id\":\"18\",\"type\":0,\"name\":\"kicked\",\"position\":4,\"parent_id\":\"10\","
        "\"permission_overwrites\":[{\"id\":\"200\",\"type\":0,\"allow\":\"1024\",\"deny\":\"0\"},{\"id\":\"7\",\"type\":1,\"allow\":\"0\",\"deny\":\"1024\"}]}"
    "]";

static const char *chan_name(void *ctx, char kind, snow id) { (void)ctx; return kind == '#' && id == 12 ? "general" : NULL; }

int main(void) {
    {   // the account: the display name where there is one
        dc_user u;
        CHECK_INT(dc_parse_user(N("{\"id\":\"7\",\"username\":\"tester\",\"global_name\":\"Test ~User~\",\"x\":{\"y\":[1]}}"), &u), DC_OK);
        CHECK(u.id == 7); CHECK_STR(u.name, "Test User");
        CHECK_INT(dc_parse_user(N("{\"id\":\"8\",\"username\":\"plain\",\"global_name\":null}"), &u), DC_OK); CHECK_STR(u.name, "plain");
        CHECK_INT(dc_parse_user(N("{\"message\":\"401: Unauthorized\",\"code\":0}"), &u), DC_EPARSE);
        CHECK_INT(dc_parse_user(N("{\"id\":\"7\",\"username\":\"cut"), &u), DC_EPARSE);
    }
    {   // servers
        dc_guild *g; int n;
        CHECK_INT(dc_parse_guilds(N("[{\"id\":\"100\",\"name\":\"Vice City\",\"owner\":false,\"permissions\":\"3072\",\"features\":[\"A\"]},"
                                    "{\"id\":\"101\",\"name\":\"~HUD_COLOUR~ \xf0\x9f\x8d\x89 Crew\",\"owner\":true,\"permissions\":\"0\"}]"), &g, &n), DC_OK);
        CHECK_INT(n, 2); CHECK(g[0].id == 100); CHECK_STR(g[0].name, "Vice City"); CHECK(g[0].perms == 3072); CHECK(!g[0].owner);
        CHECK_STR(g[1].name, "HUD_COLOUR  Crew"); CHECK(g[1].owner);
        free(g);
        CHECK_INT(dc_parse_guilds(N("[]"), &g, &n), DC_OK); CHECK_INT(n, 0); free(g);
        CHECK_INT(dc_parse_guilds(N("{\"message\":\"no\"}"), &g, &n), DC_EPARSE);
    }
    {   // my roles in a server
        snow *r; int n;
        CHECK_INT(dc_parse_roles(N("{\"user\":{\"id\":\"7\"},\"roles\":[\"200\",\"205\"],\"nick\":null}"), &r, &n), DC_OK);
        CHECK_INT(n, 2); CHECK(r[0] == 200 && r[1] == 205); free(r);
    }
    {   // channels: the text and voice ones I can see, the voice ones first, each part in Discord's order, with my permissions
        dc_guild g = {100, "Vice City", DC_PERM_VIEW | DC_PERM_SEND, 0}; snow roles[] = {200}; dc_channel *c; int n;
        CHECK_INT(dc_parse_channels(N(CHANNELS), &g, 7, roles, 1, &c, &n), DC_OK);
        CHECK_INT(n, 6);
        if (n == 6) {
            CHECK_STR(c[0].name, "Voice"); CHECK_INT(c[0].type, DC_CH_VOICE); CHECK_STR(c[0].group, "Info");   // every voice channel first
            CHECK_STR(c[1].name, "private"); CHECK_STR(c[1].group, ""); CHECK(!(c[1].perms & DC_PERM_SEND));   // my own overwrite: see, not write
            CHECK_STR(c[2].name, "general"); CHECK(c[2].perms & DC_PERM_SEND); CHECK(c[2].guild == 100);
            CHECK_STR(c[3].name, "rules"); CHECK_STR(c[3].group, "Info"); CHECK(!(c[3].perms & DC_PERM_SEND)); CHECK(c[3].last_msg == 900);
            CHECK_STR(c[4].name, "mods"); CHECK_STR(c[4].group, "Info");         // hidden from @everyone, my role lets me in
            CHECK_STR(c[5].name, "newsy"); CHECK_INT(c[5].type, DC_CH_NEWS);     // ("secret": another role's; "kicked": my own deny wins)
        }
        free(c);
        // without the role: "mods" goes, "kicked" stays out
        CHECK_INT(dc_parse_channels(N(CHANNELS), &g, 7, NULL, 0, &c, &n), DC_OK); CHECK_INT(n, 5); free(c);
        // the owner and an administrator see everything
        dc_guild own = {100, "Vice City", 0, 1}, adm = {100, "Vice City", DC_PERM_ADMIN, 0};
        CHECK_INT(dc_parse_channels(N(CHANNELS), &own, 7, NULL, 0, &c, &n), DC_OK); CHECK_INT(n, 8); if (n) CHECK(c[0].perms & DC_PERM_SEND); free(c);
        CHECK_INT(dc_parse_channels(N(CHANNELS), &adm, 7, NULL, 0, &c, &n), DC_OK); CHECK_INT(n, 8); free(c);
        // a server that shows nothing by default
        dc_guild none = {100, "Vice City", 0, 0};
        CHECK_INT(dc_parse_channels(N(CHANNELS), &none, 7, roles, 1, &c, &n), DC_OK); CHECK_INT(n, 2); free(c);   // (mods, kicked? no: private + mods)
        CHECK_INT(dc_parse_channels(N("[]"), &g, 7, NULL, 0, &c, &n), DC_OK); CHECK_INT(n, 0); free(c);
    }
    {   // direct messages: the newest conversation first, named after the people in it
        dc_channel *c; int n;
        CHECK_INT(dc_parse_dms(N("["
            "{\"id\":\"50\",\"type\":1,\"last_message_id\":\"500\",\"recipients\":[{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"}]},"
            "{\"id\":\"51\",\"type\":3,\"name\":\"The ~Crew~\",\"last_message_id\":\"900\",\"recipients\":[{\"id\":\"8\",\"username\":\"jason\"},{\"id\":\"9\",\"username\":\"lucia\"}]},"
            "{\"id\":\"52\",\"type\":3,\"name\":null,\"last_message_id\":null,\"recipients\":[{\"id\":\"8\",\"username\":\"jason\"},{\"id\":\"9\",\"username\":\"lucia\",\"global_name\":\"Lucia\"}]},"
            "{\"id\":\"53\",\"type\":0,\"name\":\"not a DM\"}]"), &c, &n), DC_OK);
        CHECK_INT(n, 3);
        if (n == 3) {
            CHECK_STR(c[0].name, "The Crew"); CHECK_STR(c[0].group, "Group"); CHECK(c[0].perms & DC_PERM_SEND);
            CHECK_STR(c[1].name, "Jason"); CHECK_INT(c[1].type, DC_CH_DM);
            CHECK_STR(c[2].name, "jason, Lucia");
        }
        free(c);
    }
    {   // messages
        dc_msg *m; int n;
        CHECK_INT(dc_parse_messages(N("["
            "{\"id\":\"1005\",\"type\":0,\"content\":\"hey <@8>, see <#12>\\nsecond ~r~line\",\"author\":{\"id\":\"9\",\"username\":\"lucia\",\"global_name\":\"Lucia\"},"
                "\"mentions\":[{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"}],\"attachments\":[],\"embeds\":[]},"
            "{\"id\":\"1004\",\"type\":19,\"content\":\"yes\",\"author\":{\"id\":\"8\",\"username\":\"jason\"},\"member\":{\"nick\":\"Vik ~g~\",\"roles\":[]},"
                "\"referenced_message\":{\"id\":\"1001\",\"content\":\"is it?\",\"author\":{\"id\":\"9\",\"username\":\"lucia\",\"global_name\":\"Lucia\"}}},"
            "{\"id\":\"1003\",\"type\":0,\"content\":\"\",\"author\":{\"id\":\"8\",\"username\":\"jason\"},\"attachments\":[{\"id\":\"1\",\"filename\":\"clip.mp4\",\"size\":5}]},"
            "{\"id\":\"1002\",\"type\":0,\"content\":\"look\",\"author\":{\"id\":\"8\",\"username\":\"jason\"},"
                "\"attachments\":[{\"filename\":\"a.png\"},{\"filename\":\"b.png\"}],\"embeds\":[{\"type\":\"link\",\"title\":\"Trailer 3\",\"description\":\"d\"}],\"sticker_items\":[{\"id\":\"3\",\"name\":\"s\"}]},"
            "{\"id\":\"1001\",\"type\":7,\"content\":\"\",\"author\":{\"id\":\"10\",\"username\":\"newbie\"}},"
            "{\"id\":\"1000\",\"type\":0,\"content\":\"\",\"author\":{\"id\":\"8\",\"username\":\"jason\"},\"referenced_message\":null},"
            "{\"type\":0,\"content\":\"no id: left out\"}"
            "]"), &m, &n, chan_name, NULL), DC_OK);
        CHECK_INT(n, 6);
        if (n == 6) {
            CHECK(m[0].id == 1005); CHECK(m[0].author_id == 9); CHECK_STR(m[0].author, "Lucia");
            CHECK_STR(m[0].line, "hey @Jason, see #general second rline"); CHECK_STR(m[0].text, "hey @Jason, see #general~n~second rline");
            CHECK_STR(m[1].author, "Vik g"); CHECK_STR(m[1].reply_to, "Lucia"); CHECK_STR(m[1].line, "yes"); CHECK_INT(m[1].type, 19);
            CHECK_STR(m[2].line, "[File: clip.mp4]"); CHECK_STR(m[2].reply_to, "");
            CHECK_STR(m[3].line, "look [2 files: a.png, ...] [Link: Trailer 3] [Sticker]"); CHECK_STR(m[3].text, "look~n~[2 files: a.png, ...]~n~[Link: Trailer 3]~n~[Sticker]");
            CHECK_STR(m[4].line, "joined the server"); CHECK_STR(m[4].author, "newbie");
            CHECK_STR(m[5].line, "(empty message)");
        }
        dc_free_messages(m, n);
        // one message object (the answer to sending one); a long one is cut for the row but kept whole for the page
        char big[6000], *p = big; p += sprintf(p, "{\"id\":\"2000\",\"content\":\"");
        for (int i = 0; i < 500; i++) p += sprintf(p, "word%d ", i);
        sprintf(p, "\",\"author\":{\"id\":\"7\",\"username\":\"tester\"}}");
        dc_msg one; CHECK_INT(dc_parse_message(N(big), &one, NULL, NULL), DC_OK);
        CHECK(strlen(one.line) < sizeof one.line); CHECK(strlen(one.line) > 200); CHECK(strstr(one.text, "word499"));
        free(one.text);
        CHECK_INT(dc_parse_message(N("{\"message\":\"Missing Access\",\"code\":50001}"), &one, NULL, NULL), DC_EPARSE);
        CHECK_INT(dc_parse_messages(N("{\"message\":\"Missing Access\"}"), &m, &n, NULL, NULL), DC_EPARSE);
    }
    {   // a server as its GUILD_CREATE tells it: the channel names are kept, the rest is skipped
        dc_ready r, all; snow g; memset(&all, 0, sizeof all);
        CHECK_INT(dc_parse_guild_info(N("{\"channels\":[{\"id\":\"11\",\"type\":0,\"name\":\"rules\"},{\"id\":\"12\",\"type\":0,\"name\":\"gen~r~eral\",\"permission_overwrites\":[{\"id\":\"1\"}]}],"
            "\"id\":\"100\",\"roles\":[{\"id\":\"100\",\"name\":\"@everyone\"}],\"members\":[{\"user\":{\"id\":\"7\"},\"roles\":[\"200\"]}],\"name\":\"Vice City\",\"member_count\":3}"), &r, &g), DC_OK);
        CHECK(g == 100); CHECK_INT(r.nguilds, 1); CHECK_INT(r.nchans, 2);
        if (r.nchans == 2) { CHECK(r.chans[1].id == 12 && r.chans[1].guild == 100); CHECK_STR(r.chans[1].name, "genreral"); }
        CHECK_INT(dc_ready_merge(&all, &r, g), DC_OK); CHECK_INT(r.nchans, 0); CHECK_INT(all.nchans, 2); CHECK_INT(all.nguilds, 1);
        CHECK_INT(dc_parse_guild_info(N("{\"id\":\"101\",\"channels\":[{\"id\":\"21\",\"type\":0,\"name\":\"lobby\"}]}"), &r, &g), DC_OK); dc_ready_merge(&all, &r, g);
        CHECK_INT(all.nchans, 3); CHECK_INT(all.nguilds, 2); if (all.nchans == 3) CHECK(all.chans[2].id == 21 && all.chans[2].guild == 101);
        // told again (a channel fewer): in place of what was held for it
        CHECK_INT(dc_parse_guild_info(N("{\"id\":\"100\",\"channels\":[{\"id\":\"12\",\"name\":\"general\"}]}"), &r, &g), DC_OK); dc_ready_merge(&all, &r, g);
        CHECK_INT(all.nchans, 2); CHECK_INT(all.nguilds, 2); { int n100 = 0; for (int i = 0; i < all.nchans; i++) n100 += all.chans[i].guild == 100; CHECK_INT(n100, 1); }
        // down for a while: nothing of it; gone: dropped
        CHECK_INT(dc_parse_guild_info(N("{\"id\":\"102\",\"unavailable\":true}"), &r, &g), DC_OK); CHECK(g == 102); CHECK_INT(r.nguilds, 0);
        dc_ready_drop(&all, 101); CHECK_INT(all.nchans, 1); CHECK_INT(all.nguilds, 1); dc_ready_drop(&all, 999); CHECK_INT(all.nguilds, 1);
        CHECK_INT(dc_parse_guild_info(N("[1]"), &r, &g), DC_EPARSE);
        CHECK_INT(dc_parse_guild_info(N("{\"channels\":[]}"), &r, &g), DC_EPARSE);
        CHECK_INT(dc_parse_guild_info(N("{\"id\":\"1\",\"channels\":[{\"id\":\"2\""), &r, &g), DC_EPARSE);
        dc_ready_free(&all);
    }
    {   // message events
        dc_event_msg ev; snow id, chan, guild;
        CHECK_INT(dc_parse_event_msg(N("{\"id\":\"900\",\"channel_id\":\"12\",\"guild_id\":\"100\",\"type\":0,\"content\":\"<@7> hi\",\"author\":{\"id\":\"9\",\"username\":\"lucia\"},"
            "\"member\":{\"nick\":null,\"roles\":[]},\"mentions\":[{\"id\":\"8\",\"username\":\"jason\"},{\"id\":\"7\",\"username\":\"tester\",\"member\":{\"roles\":[]}}]}"), 7, 0, &ev, NULL, NULL), DC_OK);
        CHECK(ev.chan == 12 && ev.guild == 100 && ev.mentions_me && ev.msg.id == 900); CHECK_STR(ev.msg.line, "@tester hi"); CHECK_STR(ev.msg.author, "lucia"); free(ev.msg.text);
        CHECK_INT(dc_parse_event_msg(N("{\"id\":\"901\",\"channel_id\":\"50\",\"content\":\"dm\",\"author\":{\"id\":\"8\",\"username\":\"jason\"},\"mentions\":[]}"), 7, 0, &ev, NULL, NULL), DC_OK);
        CHECK(ev.chan == 50 && !ev.guild && !ev.mentions_me); free(ev.msg.text);
        // a mention of the second user asked about (the bot's owner) counts too
        CHECK_INT(dc_parse_event_msg(N("{\"id\":\"903\",\"channel_id\":\"12\",\"guild_id\":\"100\",\"content\":\"<@8>\",\"author\":{\"id\":\"9\",\"username\":\"lucia\"},\"mentions\":[{\"id\":\"8\",\"username\":\"jason\"}]}"), 7, 8, &ev, NULL, NULL), DC_OK);
        CHECK(ev.mentions_me); free(ev.msg.text);
        CHECK_INT(dc_parse_event_msg(N("{\"id\":\"902\",\"content\":\"nowhere\"}"), 7, 0, &ev, NULL, NULL), DC_EPARSE);
        CHECK_INT(dc_parse_event_ids(N("{\"id\":\"900\",\"channel_id\":\"12\",\"guild_id\":\"100\"}"), &id, &chan, &guild), DC_OK); CHECK(id == 900 && chan == 12 && guild == 100);
        CHECK_INT(dc_parse_event_ids(N("{\"channel_id\":\"50\",\"message_id\":\"901\",\"version\":4}"), &id, &chan, &guild), DC_OK); CHECK(id == 901 && chan == 50 && guild == 0);
    }
    // ---- 0.6: reactions, pictures and webhooks on a message; threads; sounds; people; the app's webhook; voice states; commands
    {
        dc_msg m; dc_channel *c = NULL; int n = 0;
        CHECK_INT(dc_parse_message(N("{\"id\":\"900\",\"type\":0,\"content\":\"a *raw* ~line~\",\"webhook_id\":\"800\",\"author\":{\"id\":\"800\",\"username\":\"Sam\",\"bot\":true},"
            "\"reactions\":[{\"count\":3,\"me\":true,\"emoji\":{\"id\":null,\"name\":\"\xf0\x9f\x91\x8d\"}},{\"count\":1,\"me\":false,\"emoji\":{\"id\":\"55\",\"name\":\"pog~champ\"}},"
            "{\"count\":2,\"emoji\":{\"id\":null,\"name\":\"\xe2\x9d\xa4\"}},{\"count\":1,\"emoji\":{\"id\":null,\"name\":\"\xf0\x9f\xa6\x86\"}},{\"count\":0,\"emoji\":{\"id\":null,\"name\":\"\xf0\x9f\x94\xa5\"}}],"
            "\"attachments\":[{\"id\":\"1\",\"filename\":\"notes.txt\",\"content_type\":\"text/plain\",\"proxy_url\":\"https://media.discordapp.net/attachments/1/1/notes.txt\"},"
            "{\"id\":\"2\",\"filename\":\"a.png\",\"content_type\":\"image/png\",\"width\":640,\"height\":480,\"proxy_url\":\"https://media.discordapp.net/attachments/1/2/a.png?ex=1\"},"
            "{\"id\":\"3\",\"filename\":\"b.png\",\"content_type\":\"image/png\",\"width\":10,\"height\":10,\"proxy_url\":\"https://media.discordapp.net/attachments/1/3/b.png\"}]}"), &m, NULL, NULL), DC_OK);
        CHECK(m.webhook == 800); CHECK_INT(m.nreact, 4);
        CHECK_STR(m.react[0].name, "thumbs up"); CHECK_INT(m.react[0].count, 3); CHECK_INT(m.react[0].me, 1);
        CHECK_STR(m.react[1].name, "pogchamp"); CHECK_INT(m.react[1].me, 0); CHECK_STR(m.react[2].name, "heart"); CHECK_STR(m.react[3].name, "emoji");   // (heart: without its variation selector)
        CHECK_STR(m.pic, "https://media.discordapp.net/attachments/1/2/a.png?ex=1"); CHECK_INT(m.pic_w, 640); CHECK_INT(m.pic_h, 480);                  // the first picture, not the first file
        CHECK_STR(dc_msg_raw(&m), "a *raw* ~line~"); CHECK(strstr(m.text, "line") && !strstr(m.text, "~line~"));                                                                       // (Edit starts from what Discord has)
        free(m.text);
        CHECK_INT(dc_parse_message(N("{\"id\":\"901\",\"type\":0,\"content\":\"x\",\"author\":{\"id\":\"9\",\"username\":\"l\"},"
            "\"attachments\":[{\"id\":\"2\",\"filename\":\"a.png\",\"content_type\":\"image/png\",\"width\":640,\"height\":480,\"proxy_url\":\"http://media.discordapp.net/a.png\"},"
            "{\"id\":\"3\",\"filename\":\"v.mp4\",\"content_type\":\"video/mp4\",\"width\":640,\"height\":480,\"proxy_url\":\"https://media.discordapp.net/v.mp4\"}]}"), &m, NULL, NULL), DC_OK);
        CHECK_STR(m.pic, ""); CHECK_INT(m.nreact, 0); CHECK(m.webhook == 0); free(m.text);
        { char nm[20]; dc_emoji_name(nm, sizeof nm, "\xe2\x9d\xa4\xef\xb8\x8f", 0); CHECK_STR(nm, "heart"); dc_emoji_name(nm, sizeof nm, "", 77); CHECK_STR(nm, "emoji");
          CHECK_INT(DC_NEMOJI, 21); for (int i = 0; i < DC_NEMOJI; i++) { dc_emoji_name(nm, sizeof nm, DC_EMOJI[i].utf8, 0); CHECK_STR(nm, DC_EMOJI[i].name); } }

        // threads go under their channel (newest first); a locked one, or one in a channel without Send Messages in Threads, is read only
        dc_guild g = {100, "G", DC_PERM_VIEW | DC_PERM_SEND | DC_PERM_THREAD_SEND, 0};
        CHECK_INT(dc_parse_channels(N("[{\"id\":\"12\",\"type\":0,\"name\":\"general\",\"position\":1},{\"id\":\"17\",\"type\":15,\"name\":\"help\",\"position\":2},"
            "{\"id\":\"18\",\"type\":0,\"name\":\"quiet\",\"position\":3,\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"274877906944\"}]}]"), &g, 7, NULL, 0, &c, &n), DC_OK);
        CHECK_INT(n, 3);
        CHECK_INT(dc_add_threads(N("{\"threads\":[{\"id\":\"70\",\"type\":11,\"name\":\"older\",\"parent_id\":\"12\",\"thread_metadata\":{\"archived\":false,\"locked\":false}},"
            "{\"id\":\"90\",\"type\":12,\"name\":\"newer\",\"parent_id\":\"12\",\"thread_metadata\":{\"archived\":false,\"locked\":true}},"
            "{\"id\":\"71\",\"type\":11,\"name\":\"a post\",\"parent_id\":\"17\"},{\"id\":\"72\",\"type\":11,\"name\":\"shh\",\"parent_id\":\"18\"},"
            "{\"id\":\"73\",\"type\":11,\"name\":\"old\",\"parent_id\":\"12\",\"thread_metadata\":{\"archived\":true}},{\"id\":\"74\",\"type\":11,\"name\":\"nowhere\",\"parent_id\":\"999\"},"
            "{\"id\":\"75\",\"type\":0,\"name\":\"not a thread\",\"parent_id\":\"12\"}],\"members\":[]}"), &c, &n), DC_OK);
        CHECK_INT(n, 7);
        if (n == 7) {
            CHECK(c[0].id == 12 && c[1].id == 90 && c[2].id == 70 && c[3].id == 17 && c[4].id == 71 && c[5].id == 18 && c[6].id == 72);
            CHECK_STR(c[1].group, "Thread in #general"); CHECK_STR(c[4].group, "Post in help"); CHECK(c[2].guild == c[0].guild && c[2].parent == 12);
            CHECK(!(c[1].perms & DC_PERM_SEND)); CHECK(c[2].perms & DC_PERM_SEND); CHECK(c[4].perms & DC_PERM_SEND); CHECK(!(c[6].perms & DC_PERM_SEND)); CHECK(c[6].perms & DC_PERM_VIEW);
            CHECK(dc_is_thread(c[1].type) && dc_is_forum(c[3].type) && !dc_is_thread(c[0].type));
        }
        CHECK_INT(dc_add_threads(N("{\"threads\":[],\"members\":[]}"), &c, &n), DC_OK); CHECK_INT(n, 7);
        CHECK_INT(dc_add_threads(N("[1,2]"), &c, &n), DC_EPARSE); CHECK_INT(n, 7); free(c);

        // sounds: a server's list comes in "items", Discord's own as a bare list; one that isn't available is left out
        dc_sound *sd = NULL;
        CHECK_INT(dc_parse_sounds(N("{\"items\":[{\"name\":\"a\",\"sound_id\":\"5\",\"guild_id\":\"100\",\"available\":true},{\"name\":\"b\",\"sound_id\":\"6\",\"available\":false},{\"name\":\"\",\"sound_id\":\"7\"}]}"), &sd, &n), DC_OK);
        CHECK_INT(n, 2); if (n == 2) { CHECK(sd[0].id == 5); CHECK_STR(sd[0].name, "a"); CHECK_STR(sd[1].name, "Sound"); } free(sd);
        CHECK_INT(dc_parse_sounds(N("[{\"name\":\"quack\",\"sound_id\":\"1\"}]"), &sd, &n), DC_OK); CHECK_INT(n, 1); free(sd);
        CHECK_INT(dc_parse_sounds(N("{\"message\":\"Missing Access\"}"), &sd, &n), DC_OK); CHECK_INT(n, 0); free(sd);

        // people: the server nickname before the name people see before the user name; a picture's hash only if it is one
        dc_member *mb = NULL; char nm[40], av[160]; snow id = 0;
        CHECK_INT(dc_parse_members(N("[{\"user\":{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"},\"nick\":\"V~ik\"},{\"user\":{\"id\":\"9\",\"username\":\"lucia\",\"bot\":true},\"nick\":null},{\"nick\":\"nobody\"}]"), &mb, &n), DC_OK);
        CHECK_INT(n, 2); if (n == 2) { CHECK(mb[0].id == 8); CHECK_STR(mb[0].name, "Vik"); CHECK(!mb[0].bot); CHECK_STR(mb[1].name, "lucia"); CHECK(mb[1].bot); } free(mb);
        CHECK_INT(dc_parse_person(N("{\"id\":\"42\",\"username\":\"sam\",\"global_name\":\"Sam\",\"avatar\":\"a_0f3c\"}"), &id, nm, sizeof nm, av, sizeof av), DC_OK);
        CHECK(id == 42); CHECK_STR(nm, "Sam"); CHECK_STR(av, "https://cdn.discordapp.com/avatars/42/a_0f3c.png?size=128");
        CHECK_INT(dc_parse_person(N("{\"id\":\"42\",\"username\":\"sam\",\"avatar\":\"../../x?y=\\\"\"}"), NULL, nm, sizeof nm, av, sizeof av), DC_OK); CHECK_STR(nm, "sam"); CHECK_STR(av, "");
        CHECK_INT(dc_parse_person(N("{\"username\":\"nobody\"}"), &id, nm, sizeof nm, av, sizeof av), DC_EPARSE);

        // the app's webhook: one this bot made, with a token that can go into a URL; other people's and other kinds are passed over
        dc_hook h;
        CHECK_INT(dc_parse_hook(N("[{\"id\":\"1\",\"type\":1,\"token\":\"theirs\",\"application_id\":null,\"user\":{\"id\":\"9\"}},{\"id\":\"2\",\"type\":2,\"application_id\":\"7\"},"
            "{\"id\":\"3\",\"type\":1,\"token\":\"bad/token\",\"application_id\":\"7\"},{\"id\":\"4\",\"type\":1,\"token\":\"good-Tok_1\",\"application_id\":\"7\"},{\"id\":\"5\",\"type\":1,\"token\":\"later\",\"user\":{\"id\":\"7\"}}]"), 7, &h), 0);
        CHECK(h.id == 4); CHECK_STR(h.token, "good-Tok_1");
        CHECK_INT(dc_parse_hook(N("{\"id\":\"6\",\"type\":1,\"token\":\"made\",\"user\":{\"id\":\"7\"}}"), 7, &h), 0); CHECK(h.id == 6);
        CHECK(dc_parse_hook(N("[]"), 7, &h) != 0); CHECK(dc_parse_hook(N("[{\"id\":\"1\",\"type\":1,\"application_id\":\"7\"}]"), 7, &h) != 0);

        // who is in a server's voice channels when the bot arrives (names from the members that come along), and one change
        dc_vstate *vs = NULL, one;
        CHECK_INT(dc_parse_guild_voice(N("{\"id\":\"100\",\"voice_states\":[{\"channel_id\":\"16\",\"user_id\":\"8\",\"self_mute\":true},{\"channel_id\":\"16\",\"user_id\":\"9\",\"mute\":true},{\"channel_id\":\"15\",\"user_id\":\"10\"}],"
            "\"members\":[{\"user\":{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"}},{\"user\":{\"id\":\"9\",\"username\":\"lucia\"},\"nick\":\"Lu\"}]}"), &vs, &n), DC_OK);
        CHECK_INT(n, 3); if (n == 3) { CHECK(vs[0].guild == 100 && vs[0].chan == 16 && vs[0].user == 8); CHECK_STR(vs[0].name, "Jason"); CHECK_INT(vs[0].mute, 1); CHECK_STR(vs[1].name, "Lu"); CHECK_INT(vs[1].mute, 1); CHECK_STR(vs[2].name, ""); CHECK_INT(vs[2].mute, 0); }
        free(vs);
        CHECK_INT(dc_parse_guild_voice(N("{\"id\":\"100\"}"), &vs, &n), DC_OK); CHECK_INT(n, 0); free(vs);
        CHECK_INT(dc_parse_voice_state(N("{\"guild_id\":\"100\",\"channel_id\":null,\"user_id\":\"8\",\"member\":{\"user\":{\"id\":\"8\",\"username\":\"jason\"}}}"), &one), DC_OK);
        CHECK(one.guild == 100 && one.chan == 0 && one.user == 8); CHECK_STR(one.name, "jason");
        CHECK_INT(dc_parse_voice_state(N("{\"guild_id\":\"100\"}"), &one), DC_EPARSE);

        // a command somebody used: its name, its text (cleaned for the game), who; a token that can't go into a URL is dropped
        dc_interaction it;
        CHECK_INT(dc_parse_interaction(N("{\"id\":\"5\",\"type\":2,\"token\":\"tok_A-1.b\",\"member\":{\"user\":{\"id\":\"8\",\"username\":\"jason\"},\"nick\":\"Vik\"},"
            "\"data\":{\"name\":\"toast\",\"options\":[{\"name\":\"n\",\"type\":4,\"value\":3},{\"name\":\"message\",\"type\":3,\"value\":\"hi ~r~there\\nall\"}]}}"), &it), DC_OK);
        CHECK(it.id == 5 && it.user == 8); CHECK_STR(it.name, "toast"); CHECK_STR(it.who, "Vik"); CHECK_STR(it.token, "tok_A-1.b"); CHECK(!strchr(it.text, '~') && !strchr(it.text, '\n') && strstr(it.text, "there"));
        CHECK_INT(dc_parse_interaction(N("{\"id\":\"5\",\"type\":2,\"token\":\"tok/../x\",\"user\":{\"id\":\"8\",\"username\":\"jason\"},\"data\":{\"name\":\"toast\"}}"), &it), DC_OK); CHECK_STR(it.token, ""); CHECK_STR(it.text, ""); CHECK_STR(it.who, "jason");
        CHECK_INT(dc_parse_interaction(N("{\"id\":\"5\",\"type\":3,\"token\":\"t\",\"data\":{\"name\":\"toast\"}}"), &it), DC_EPARSE);     // (a button press, not a command)
        dc_reaction rc;
        CHECK_INT(dc_parse_reaction(N("{\"user_id\":\"9\",\"channel_id\":\"12\",\"message_id\":\"900\",\"emoji\":{\"id\":null,\"name\":\"\xf0\x9f\x94\xa5\"}}"), &rc), DC_OK);
        CHECK(rc.chan == 12 && rc.msg == 900 && rc.user == 9); CHECK_STR(rc.name, "fire");
        CHECK_INT(dc_parse_reaction(N("{\"user_id\":\"9\"}"), &rc), DC_EPARSE);
    }
    T_END();
}
