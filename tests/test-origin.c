// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/TV119Source.h"
int main(void) {
    assert(tvSourceOf(0,0,false)==TVUnmarked);
    assert(tvSourceOf(0,0,true)==TVRemote);
    assert(tvSourceOf(0,3,false)==TVTransition);
    assert(tvSourceOf(0,3,true)==TVMixed);
    assert(tvSourceOf(3,3,false)==TVDirect);
    assert(tvSourceOf(3,3,true)==TVMixed);
    assert(tvSourceOf(3,2,false)==TVTransition);
    assert(tvSourceOf(3,2,true)==TVMixed);
    assert(tvSourceOf(0,2,true)==TVMixed);
    assert(tvSourceOf(2,2,true)==TVRemote);
    assert(tvSourceOf(2,2,false)==TVUnmarked);
    assert(tvSourceOf(3,5,false)==TVTransition);
    assert(!strcmp(tvSourceName(TVRemote),"A14_REMOTE"));
    assert(!strcmp(tvSourceName(TVDirect),"A11_DIRECT"));
    assert(!strcmp(tvSourceName(TVMixed),"MIXED"));
    assert(!strcmp(tvSourceName(TVUnmarked),"UNMARKED"));
    puts("PASS direct, remote, idle, rapid flip, ambiguous windows excluded");
    return 0;
}
