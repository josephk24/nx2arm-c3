// nx2arm-c3 (c3auto): the pictures of Crysis 3's vehicle pad, one table for the touch keys (gfx_vk_present.c cv_car) and for the game's prompts (devtools/c3_car_prompts.py
// reads this file), so the two always match. Units: pixels of the theme's 184 pixel key, from its centre, y down. P x,y ...: a filled polygon; S x0,y0 x1,y1 w: a line, w half
// its width; C x,y r: a disc; R x,y r w: a ring; A r w: the ring's left and right arcs only; B x,y hx,hy r: a filled rounded box
#define C3_CAR_N 8
enum { C3_CAR_GO, C3_CAR_BACK, C3_CAR_BRAKE, C3_CAR_OUT, C3_CAR_SEAT, C3_CAR_BOOST, C3_CAR_GUN, C3_CAR_GUN2 };
static const struct { const char *key, *en, *zh, *shape; unsigned char rgb[3]; } C3_CAR[C3_CAR_N] __attribute__((unused)) = {   // key: the game's name of the button; rgb: the Colour look (Nanosuit: white)
    {"nx_zr", "Accelerate", "加速", "P 0,-58 48,-6 19,-6 19,52 -19,52 -19,-6 -48,-6", {80, 220, 100}},
    {"nx_zl", "Brake / reverse", "刹车／倒车", "P 0,58 48,6 19,6 19,-52 -19,-52 -19,6 -48,6", {240, 70, 60}},
    {"nx_b", "Handbrake", "手刹", "R 0,0 36 5;S 0,-19 0,5 5.5;C 0,19 6;A 55 5", {255, 176, 40}},
    {"nx_y", "Get out", "下车", "S -8,-48 -48,-48 5;S -48,-48 -48,48 5;S -48,48 -8,48 5;S -20,0 36,0 7;P 28,-26 60,0 28,26", {255, 255, 255}},
    {"nx_a", "Change seat", "换座", "S -20,-46 -9,8 11;S -9,14 28,14 11;S -34,50 34,50 4.5;P 30,37 54,50 30,63;P -30,37 -54,50 -30,63", {90, 165, 255}},
    {"nx_l3", "Boost", "加力", "P 16,-60 -36,10 -6,10 -16,60 36,-14 6,-14", {0, 210, 240}},
    {"nx_l", "Main gun", "主武器", "S 2,-12 54,-34 8;B -14,-2 27,16 7;P -38,54 -20,22 8,22 26,54", {255, 210, 40}},
    {"nx_r", "Second gun", "副武器", "P 0,-60 15,-32 15,24 -15,24 -15,-32;P -20,2 -36,34 -20,28;P 20,2 36,34 20,28;P -9,33 9,33 0,60", {255, 140, 50}},
};
