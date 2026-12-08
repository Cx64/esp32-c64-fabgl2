#include <stdbool.h>
#include <stdint.h>
extern void c64_Init(void);
extern void c64_Step(void);
extern void c64_Start(char * filename);
extern void c64_Input(int key);
extern void c64_GetVicPerfState(uint8_t * out_mode, uint8_t * out_sprites);
extern void c64_set_sid_model(bool use8580);

