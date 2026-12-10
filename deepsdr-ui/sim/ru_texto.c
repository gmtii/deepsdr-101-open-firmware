/*
 * EL CIRILICO, PINTADO Y MEDIDO.
 *
 * POR QUE EXISTE - 10/12/2026. La imagen rusa dibuja sus letras por un
 * camino propio: los glifos cirilicos no estan en la tabla de la fuente,
 * van aparte a 2 bits por pixel. Si ese camino se rompe, glyph_for()
 * devuelve el espacio y la pantalla sale EN BLANCO sin que nada falle:
 * compila, enlaza, arranca, y no hay texto.
 *
 * Por eso esto no comprueba que compile: lo PINTA en out/ru_texto.ppm,
 * que se mira, y mide lo que mirando no se ve -que los anchos crecen con
 * el tamano de la fuente, o sea que cada tipografia esta usando SU juego
 * de glifos y no el de otra-.
 *
 * Las cadenas son las de verdad de la radio, sacadas de tools/datos/
 * ru.tsv, mas la fila de las letras que mas se rompen: Ё Й Щ Ъ Ы Ь Э Ю Я,
 * que son las que llevan acento, cola o dos cuerpos.
 */
#include "lcd_sim.h"
#include "gfx2.h"
#include "palette.h"
#include "font_ui_11.h"
#include "font_ui_14.h"
#include "font_ui_14b.h"
#include "font_ui_18b.h"
#include <stdio.h>
const palette_t *g_pal = &k_pal_oscura;
static const char *k[] = {
  "Аналог  Цифра  Изображения  Разное  Модули",
  "Биения/дрейф  Точная настр.  Поиск SSB  КВ  СВ",
  "Морские, 2 м   Авиация   Вещание FM   Крупный шаг",
  "ЁёЙйЩщЪъЫыЬьЭэЮюЯя  0123456789  ABC abc"
};
static void pinta(gfx2_surf_t *s, void *c){
  int i; (void)c;
  gfx2_fill(s,0,0,GFX2_W,GFX2_H,gfx2_rgb(PAL_SURF_0));
  for(i=0;i<4;i++){
    gfx2_text(s, 10, (int16_t)(10+i*46), k[i], &font_ui_18b, gfx2_rgb(PAL_INK));
    gfx2_text(s, 10, (int16_t)(32+i*46), k[i], &font_ui_14b, gfx2_rgb(PAL_INK));
  }
  gfx2_text(s, 10, 200, k[0], &font_ui_14, gfx2_rgb(PAL_INK));
  gfx2_text(s, 10, 222, k[0], &font_ui_11, gfx2_rgb(PAL_INK));
}
int main(void){
  int i, mal=0;
  lcd_sim_reset(0x0000);
  gfx2_render_screen(pinta, 0);
  lcd_sim_write_ppm("out/ru_texto.ppm");
  for(i=0;i<4;i++){
    int w11=gfx2_text_w(k[i],&font_ui_11), w18=gfx2_text_w(k[i],&font_ui_18b);
    printf("  linea %d: %3d px en 11, %3d px en 18b\n", i, w11, w18);
    if(w11<=0||w18<=w11) mal++;
  }
  printf("  %s\n", mal?"MAL":"los anchos crecen con el tamano, ok");
  return mal?1:0;
}
