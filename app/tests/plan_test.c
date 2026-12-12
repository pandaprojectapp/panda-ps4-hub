#include <stdio.h>
#include <stdbool.h>
#include <assert.h>
#include <stdarg.h>
#include <string.h>
#include "install/install.h"
static int plan(const char **f, int n, int *o){ char r[128]; return inst_plan(f,NULL,n,900,"",NULL,o,8,r,sizeof r); }
int main(void){
  int o[8], n;
  const char *a[] = {"The Little Acre/The Little Acre (CUSA06510) - 1.00 Game.pkg", "The Little Acre/The Little Acre (CUSA06510) - 1.01 Fix Game Info.pkg"};
  n = plan(a,2,o); assert(n==2 && o[0]==0 && o[1]==1);
  const char *b[] = {"G_v1.00_[11.00].pkg","G_BACKPORT_v1.00_[5.05-6.72-7.xx-9.00].pkg","G_v1.05_[11.00].pkg","readme.txt"};
  n = plan(b,4,o); printf("b: n=%d %d %d\n", n, o[0], n>1?o[1]:-1); assert(n>=1 && o[0]==1);
  const char *c[] = {"Goat (CUSA46680) v2.08.pkg","Goat (CUSA46680) v1.00.pkg","Goat DLC Pack 1.pkg"};
  n = plan(c,3,o); assert(n==3 && o[0]==1 && o[1]==0 && o[2]==2);
  const char *sv[] = {"Stardew.Valley_CUSA06840_v1.00_[5.05].pkg","Stardew.Valley_CUSA06840_v1.63_BACKPORT_[5.05-6.72-7.xx].pkg"};
  n = plan(sv,2,o); assert(n==2 && o[0]==0 && o[1]==1);   /* бэкпорт патча не заменяет игру */
  const char *d[] = {"Subnautica Repack [FR_122].pkg"};
  n = plan(d,1,o); assert(n==1 && o[0]==0);
  const char *e[] = {"G_v1.00_[5.05].pkg"};
  n = plan(e,1,o); assert(n==1);
  const char *cp[] = {"Clover.Pit.CUSA58411.Unholy.Fusion-CyB1K.pkg","EP7107-CUSA58411_00-0317175623617738-A0100-V0100-CyB1K.pkg","EP7107-CUSA58411_00-0317175623617738-A0101-V0100-CyB1K.pkg",".pad/65536"};
  uint64_t cs[] = {1048576, 230686720, 241106944, 65536}; char r[128];
  n = inst_plan(cp,cs,4,900,"",NULL,o,8,r,sizeof r); assert(n==3 && o[0]==1 && o[1]==2 && o[2]==0);   /* Fusion на 1 МБ — допконтент: после игры, а не вместо неё */
  /* NBA 2K16: «1.06.PATCH.REPACK» — патч, хоть и Repack; игра — файл без версии */
  const char *nba[] = {"NBA 2K16/N_02764-LaKiTu.pkg","NBA 2K16/N_02764_1.06.PATCH.REPACK.PS4-GCMR.pkg"};
  uint64_t ns[] = {43872092160ull, 2383609856ull};
  n = inst_plan(nba,ns,2,1100,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==0 && o[1]==1);
  /* Watch Dogs Legion: бэкпорт без версии — патч к игре, ставится после неё */
  const char *wd[] = {"W/W_CUSA13035_01_v1.24.pkg","W/W_CUSA13035_02_Backport_[5.05-7.55].pkg"};
  uint64_t ws[] = {41618000000ull, 225000000ull};
  n = inst_plan(wd,ws,2,702,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==0 && o[1]==1);
  /* «Game + DLC» в имени корневой папки — это ещё не DLC */
  const char *gd[] = {"Oddworld.Incl.Update.and.DLC/Oddworld.PS4.pkg","Oddworld.Incl.Update.and.DLC/Oddworld.Update.v1.06.PS4.pkg","Oddworld.Incl.Update.and.DLC/Oddworld.Alfs.Escape.DLC.PS4.pkg"};
  uint64_t gs[] = {4872000000ull, 2741000000ull, 1048576};
  n = inst_plan(gd,gs,3,900,"",NULL,o,8,r,sizeof r); assert(n==3 && o[0]==0 && o[1]==1 && o[2]==2);

  /* случаи с прогона всего каталога (декабрь 2026) */
  const char *g1[] = {"Stray (CUSA24899) - 1.04 Game.pkg"};   /* игра с версией в имени — не «только патч» */
  n = inst_plan(g1,NULL,1,900,"",NULL,o,8,r,sizeof r); assert(n==1 && !strcmp(r,"Совместимо"));
  const char *g2[] = {"Dreams_CUSA04301_v2.64_FULLGAME_[9.00]_X.pkg","Dreams_CUSA04301_v2.64_OptionalFix_[9.00]_X.pkg","Backport/Dreams_CUSA04301_v2.64_BACKPORT_[5.05-6.72-7.xx-8.xx]_X.pkg"};
  uint64_t s2[] = {19000000000ull, 9000000, 50000000};
  n = inst_plan(g2,s2,3,900,"",NULL,o,8,r,sizeof r); assert(n==1 && o[0]==0);   /* на 9.00 — сама игра, без бэкпорта */
  n = inst_plan(g2,s2,3,672,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==0 && o[1]==2);   /* на 6.72 — игра + бэкпорт */
  const char *g3[] = {"Shatterline_CUSA55990_v1.00_[11.00]_X.pkg","Shatterline_CUSA55990_v1.03_BACKPORT_[5.05-6.72-7.xx-9.00-11.00]_X.pkg"};
  uint64_t s3[] = {26000000000ull, 1000000000};
  n = inst_plan(g3,s3,2,900,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==0 && o[1]==1);   /* база [11.00] спасена бэкпортом */
  const char *g4[] = {"X (CUSA1) - 1.00 Game.pkg","X (CUSA1) - 1.03 Fix Game Info.pkg","X (CUSA1) - 1.03 Rus.pkg"};
  n = plan(g4,3,o); assert(n==2 && o[1]==2);   /* русский патч, а не «Fix Game Info» */
  const char *g5[] = {"P5R EU CUSA17419/Persona.5.Royal.PS4-DUPLEX.pkg","P5R EU CUSA17419/Persona.5.Royal.Update.v1.01.PS4-DUPLEX.pkg",
                      "P5R USA CUSA17416/UP0177-CUSA17416_00-PERSONA5R0000000-A0100-V0100.pkg","P5R USA CUSA17416/UP0177-CUSA17416_00-PERSONA5R0000000-A0101-V0101 backport 5.05.pkg"};
  n = inst_plan(g5,NULL,4,900,"","Persona 5 Royal (CUSA17416) [1.01]",o,8,r,sizeof r); assert(n==2 && o[0]==2 && o[1]==3);   /* регион из названия */
  n = inst_plan(g5,NULL,4,900,"","Persona 5 Royal (CUSA17419 / CUSA17416)",o,8,r,sizeof r); assert(n==4);   /* названы обе — ставим обе */
  const char *g6[] = {"EP4040-CUSA11454_00-ASTRALDIVESUIT00-A0000-V0100.pkg","EP4040-CUSA11454_00-CONTROL000000000-A0100-V0112.pkg"};
  n = plan(g6,2,o); assert(n==2 && o[0]==1 && o[1]==0);   /* A0000 — доп. контент, а не игра */
  const char *g7[] = {"[CUSA20255] [Game] [v01.00] [TKJ13.CyB1K] C.pkg","[CUSA20255] [Patch] [v01.01] [TKJ13.CyB1K] C.pkg"};
  n = plan(g7,2,o); assert(n==2 && o[0]==0 && o[1]==1);   /* «13.CyB1K» — не прошивка 13 */
  const char *g8[] = {"G_v1.00_[FW900].pkg"};
  n = inst_plan(g8,NULL,1,672,"",NULL,o,8,r,sizeof r); assert(n==0);   /* FW900 на 6.72 не идёт */
  /* «Update1.12», «UPD_v1_08», «Patch1.01» — версии после слова: патч ставится после игры, а не вместо неё */
  const char *ed[] = {"E/1-EP0177-CUSA26204_00-TED0000000000000.v1.00.pkg","E/2-EP0177-CUSA26204_00-TED0000000000000.Update1.12.pkg"};
  uint64_t es[] = {4748738560ull, 4819320832ull};
  n = inst_plan(ed,es,2,900,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==0 && o[1]==1);
  const char *dm[] = {"doom/CUSA15594-DOOM.pkg","doom/CUSA15594-DOOM_UPD_v1_08.pkg"};
  uint64_t ds[] = {460000000ull, 510000000ull};
  n = inst_plan(dm,ds,2,1100,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==0 && o[1]==1);
  const char *cod[] = {"C/C_CUSA15283_Patch1.01_BackPort_5.05_rus.pkg","C/C_CUSA15283_Patch1.01.pkg","C/C_CUSA15283_Game1.00.pkg"};
  uint64_t cods[] = {46563065856ull, 46555070464ull, 9779347456ull};
  n = inst_plan(cod,cods,3,900,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==2);
  /* «GAME [11.00]» заглавными + бэкпорт [9.00]; «Fix version» — не игра */
  const char *sw[] = {"S/S_CUSA43805_v1.05 BACKPORT [9.00].pkg","S/S_CUSA43805_v1.05 Fix version.pkg","S/S_CUSA43805_v1.05 GAME [11.00].pkg"};
  uint64_t sws[] = {44761088ull, 7667712ull, 22977904640ull};
  n = inst_plan(sw,sws,3,900,"",NULL,o,8,r,sizeof r); assert(n==2 && o[0]==2 && o[1]==0);
  n = inst_plan(sw,sws,3,505,"",NULL,o,8,r,sizeof r); assert(n==0);
  /* «_Game.of.Crone» — DLC, не игра */
  const char *gk[] = {"G/G_CUSA10811_v1.05_BACKPORT_[5.05].pkg","G/G_CUSA10811_v1.00_[6.72].pkg","G/G_CUSA10811_Game.of.Crone.pkg"};
  uint64_t gks[] = {610000000ull, 280000000ull, 2000000ull};
  n = inst_plan(gk,gks,3,900,"",NULL,o,8,r,sizeof r); assert(n==3 && o[0]==1 && o[2]==2);
  /* Тегированный совместимый оригинал [9.00] предпочтительнее бэкпорта [5.05-8.xx] той же версии (CUSA09216) */
  const char *ts[] = {
    "Sims4_CUSA09216_v1.00.pkg",
    "Sims4_CUSA09216_v1.95_[9.00].pkg",
    "Sims4_CUSA09216_v1.95_BACKPORT_[5.05-8.xx].pkg"
  };
  n = inst_plan(ts, NULL, 3, 900, "", NULL, o, 8, r, sizeof r);
  assert(n == 2 && o[0] == 0 && o[1] == 1 && !strcmp(r, "Совместимо"));
  n = inst_plan(ts, NULL, 3, 672, "", NULL, o, 8, r, sizeof r);
  assert(n == 2 && o[0] == 0 && o[1] == 2 && !strcmp(r, "Будет установлен бэкпорт"));
  /* Нетегированный оригинал без гарантии совместимости по-прежнему уступает бэкпорту */
  const char *ut[] = {
    "Game_CUSA99998_v1.00.pkg",
    "Game_CUSA99998_v1.05.pkg",
    "Game_CUSA99998_v1.05_BACKPORT_[5.05-7.xx].pkg"
  };
  n = inst_plan(ut, NULL, 3, 900, "", NULL, o, 8, r, sizeof r);
  assert(n == 2 && o[0] == 0 && o[1] == 2 && !strcmp(r, "Будет установлен бэкпорт"));
  puts("plan ok"); return 0; }
