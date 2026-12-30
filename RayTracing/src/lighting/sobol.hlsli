// SPDX-License-Identifier: MIT
// Coordinate two of the base-two Sobol sequence. Direction j has the
// binomial coefficients of row j modulo two, starting at the top bit.
// Each set index bit j contributes to all bit positions that are subsets
// of j. Fold one binary digit at a time, then reverse to put 1/2 first.
// The same points as the direction-number loop in the test, in five steps.
uint SobolSecond(uint i) {
  i ^= (i >> 1) & 0x55555555u;
  i ^= (i >> 2) & 0x33333333u;
  i ^= (i >> 4) & 0x0f0f0f0fu;
  i ^= (i >> 8) & 0x00ff00ffu;
  i ^= i >> 16;
  return reversebits(i);
}
