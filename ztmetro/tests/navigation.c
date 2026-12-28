#define main ztmetro_main
#include "../ztmetro.c"
#undef main
#include <assert.h>

int main(void) {
    char key[128], temp[] = "/tmp/ztos-nav-test.XXXXXX";
    const char *token = "0123456789abcdef0123456789abcdef";
    assert(mkdtemp(temp));
    assert(setenv("XDG_RUNTIME_DIR", temp, 1) == 0);
    char path[256];
    snprintf(path, sizeof path, "%s/ztos-navigation", temp);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    dprintf(fd, "%d %lld %s\n", getpid(), nav_clock()+8000, token);
    close(fd);
    assert(nav_owner(temp, getuid(), token) == getpid());
    assert(!nav_owner(temp, getuid(), "expired"));
    assert(!nav_owner(temp, getuid()+1, token));
    assert(!chmod(path, 0644));
    assert(!nav_owner(temp, getuid(), token));
    assert(!chmod(path, 0600));
    command_key("env ZTOS_ZYGOTE=0 /home/alarm/.local/share/ztos/apps/com.zerone.maps", key, sizeof key);
    assert(!strcmp(key, "com.zerone.maps"));
    command_key("/usr/bin/env A=1 B=2 /usr/local/bin/foo", key, sizeof key);
    assert(!strcmp(key, "foo"));
    command_key("ztos-android launch org.example.demo", key, sizeof key);
    assert(!strcmp(key, "org.example.demo"));
    static struct zt_server s;
    struct tile *t = s.tiles;
    snprintf(t->command, sizeof t->command, "env ZTOS_ZYGOTE=0 /home/alarm/.local/share/ztos/apps/com.zerone.maps");
    int sizes[] = { TILE_SMALL, TILE_MEDIUM, TILE_WIDE };
    for (int k=0;k<3;k++) {
        int lines=0;
        t->size=sizes[k];
        tile_signal_begin(t);
        tile_signal_field(t, &lines, "session",token);
        tile_signal_commit(&s,0);
        assert(t->live && (t->flip>90)==(t->size!=TILE_SMALL));
        tile_signal_clear(&s,0);
        assert(!t->live && t->flip==0);
    }
    fd = open(path,O_WRONLY | O_TRUNC);
    assert(fd>=0);
    dprintf(fd,"%d %lld %s\n",getpid(),nav_clock()-1,token);
    close(fd);
    assert(!nav_owner(temp,getuid(),token));
    int lines = 0;
    tile_signal_begin(t);
    tile_signal_field(t, &lines, "session", token);
    tile_signal_field(t, &lines, "line", "Turn left");
    tile_signal_commit(&s, 0);
    assert(!t->live && !t->live_lines[0][0]);
    fd = open(path,O_WRONLY | O_TRUNC);
    assert(fd>=0);
    dprintf(fd,"%d %lld %s\n",getpid(),nav_clock()+60000,token);
    close(fd);
    assert(!nav_owner(temp,getuid(),token));
    unlink(path);
    rmdir(temp);
    puts("PASS: wrapped command identity, lease, expiry, three tile sizes and clear");
    return 0;
}
