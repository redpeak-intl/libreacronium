#ifndef CPUTEMP_H
#define CPUTEMP_H
/* Температура CPU в °C или -1, если датчик не поддержан. approx = 1, если
   максимум (TjMax) предположен, а не прочитан из процессора. */
int cpu_temperature(int *approx);
#endif
