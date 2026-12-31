/* Включает только функцию выбора частоты из проверяемого снимка XNU. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
static int off;
int sumire_panel_asleep(void) { return off; }
#include "sumire-idle.inc"

int main(void)
{
    unsigned tests=0;
    for (off=0;off<=1;off++)
        for (int cap=0;cap<=1;cap++)
            for (int temp=-39;temp<150;temp++)
                for (int hot=50;hot<=95;hot++) {
                    int old=cap ? temp>hot-10 : temp>=hot;
                    int result=s71_cpu_limit(cap,temp,hot);
                    assert(result==old || (off && result));
                    assert(!off || result);
                    assert(!result || (old || off));
                    tests++;
                }
    int limit=0,temperature=0;
    unsigned wake=0,sleep=0,cold=0,release=0,held=0,n=0;
    char line[64];
    off=0;
    while (fgets(line,sizeof line,stdin)) {
        if (!strcmp(line,"initial\n")) { limit=0; off=0; continue; }
        if (!strcmp(line,"sleep\n")) { sleep++; off=1; continue; }
        if (!strcmp(line,"awake\n")) { wake++; off=0; continue; }
        assert(sscanf(line,"temp %d",&temperature)==1);
        assert(temperature>-40 && temperature<150);
        int after=s71_cpu_limit(limit,temperature,70);
        if (off && temperature<=60) { assert(after); held++; }
        if (!off && temperature<=60) { assert(!after); cold++; }
        if (limit && !after) { assert(!off && temperature<=60); release++; }
        if (temperature>=70) assert(after);
        limit=after;
        n++;
    }
    assert(!ferror(stdin) && n && wake && sleep && held && cold && release);
    printf("%u cases, %u events, %u sleeps, %u wakes, %u cool while dark, %u restores while lit OK\n",
           tests,n,sleep,wake,held,release);
    return 0;
}
