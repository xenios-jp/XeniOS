/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Precompiled combinations of the generic scalar operations. Each six-bit
// tag encodes Kind and one register-forwarding bit. Low bits run first.
// The dispatch vocabulary uses combinations seen across multiple titles.
// Operands and branch targets are supplied only at runtime.
// Tags describe only the operation and whether its input was forwarded.
// Register indices, immediates, and branch destinations remain runtime data.
template <unsigned... Tags, size_t... I>
__attribute__((always_inline)) inline unsigned bundle_body(
    Context* c, DispatchCache* cache, const Pair* p, uint64_t& gpr, double& fp,
    Mapping map, std::index_sequence<I...>) {
  unsigned done = 0;
  bool all =
      ((apply<Kind(Tags >> 1), (Tags & 1) != 0>(
            c, cache, (I & 1) ? p[I / 2].right : p[I / 2].left, gpr, fp, map) &&
        (++done, true)) &&
       ...);
  return all ? sizeof...(Tags) : done;
}
template <unsigned... Tags>
uint32_t bundle(Context* c, DispatchCache* cache, uint32_t pc, const Pair* p,
                uint64_t gpr, double fp, Mapping map) {
  constexpr unsigned count = sizeof...(Tags);
  auto fn = p[count / 2].fn;
  auto done = bundle_body<Tags...>(c, cache, p, gpr, fp, map,
                                   std::make_index_sequence<count>{});
  if (done != count) {
    return pc + done * 4;
  }
  [[clang::musttail]] return fn(c, cache, pc + count * 4, p + count / 2, gpr,
                                fp, map);
}
Step choose4(uint64_t key) {
  switch (key) {
    case 11717420ull:
      return bundle<44, 44, 44, 44>;
    case 3449674ull:
      return bundle<10, 13, 10, 13>;
    case 3343152ull:
      return bundle<48, 12, 48, 12>;
    case 3195660ull:
      return bundle<12, 12, 12, 12>;
    case 4493386ull:
      return bundle<10, 1, 9, 17>;
    case 12139411ull:
      return bundle<19, 46, 19, 46>;
    case 2675341ull:
      return bundle<13, 10, 13, 10>;
    case 2364053ull:
      return bundle<21, 10, 1, 9>;
    case 13315250ull:
      return bundle<50, 50, 50, 50>;
    case 12133294ull:
      return bundle<46, 14, 18, 46>;
    case 4498673ull:
      return bundle<49, 19, 10, 17>;
    case 4498506ull:
      return bundle<10, 17, 10, 17>;
    case 12250030ull:
      return bundle<46, 46, 46, 46>;
    case 3187466ull:
      return bundle<10, 12, 10, 12>;
    case 3969097ull:
      return bundle<9, 1, 9, 15>;
    case 5178608ull:
      return bundle<48, 19, 48, 19>;
    case 11586316ull:
      return bundle<12, 44, 12, 44>;
    case 12765996ull:
      return bundle<44, 44, 44, 48>;
    case 2130432ull:
      return bundle<0, 8, 8, 8>;
    case 7905960ull:
      return bundle<40, 10, 10, 30>;
    case 526218ull:
      return bundle<10, 30, 0, 2>;
    case 2097280ull:
      return bundle<0, 2, 0, 8>;
    case 2630152ull:
      return bundle<8, 8, 2, 10>;
    case 2646658ull:
      return bundle<2, 10, 6, 10>;
    case 2130566ull:
      return bundle<6, 10, 8, 8>;
    case 590344ull:
      return bundle<8, 8, 16, 2>;
    case 80786ull:
      return bundle<18, 46, 19, 0>;
    case 5170318ull:
      return bundle<14, 18, 46, 19>;
    case 3326764ull:
      return bundle<44, 12, 44, 12>;
    case 13419594ull:
      return bundle<10, 17, 12, 51>;
    case 304393ull:
      return bundle<9, 20, 10, 1>;
    case 304494ull:
      return bundle<46, 21, 10, 1>;
    case 12782636ull:
      return bundle<44, 48, 48, 48>;
    case 3343148ull:
      return bundle<44, 12, 48, 12>;
    case 12390977ull:
      return bundle<1, 9, 17, 47>;
    case 2364052ull:
      return bundle<20, 10, 1, 9>;
    case 13315120ull:
      return bundle<48, 48, 50, 50>;
    case 33280ull:
      return bundle<0, 8, 8, 0>;
    case 9054370ull:
      return bundle<34, 34, 34, 34>;
    case 13157170ull:
      return bundle<50, 12, 12, 50>;
    case 3198092ull:
      return bundle<12, 50, 12, 12>;
    case 12663827ull:
      return bundle<19, 48, 19, 48>;
    case 5170414ull:
      return bundle<46, 19, 46, 19>;
    case 3351308ull:
      return bundle<12, 12, 50, 12>;
    case 2703937ull:
      return bundle<1, 9, 20, 10>;
    case 11717388ull:
      return bundle<12, 44, 44, 44>;
    case 12242098ull:
      return bundle<50, 50, 44, 46>;
    case 11586352ull:
      return bundle<48, 44, 12, 44>;
    case 11733804ull:
      return bundle<44, 44, 48, 44>;
    case 11731760ull:
      return bundle<48, 12, 48, 44>;
    case 7989150ull:
      return bundle<30, 30, 30, 30>;
    case 4912271ull:
      return bundle<15, 18, 47, 18>;
    case 5184430ull:
      return bundle<46, 46, 49, 19>;
    case 12249996ull:
      return bundle<12, 46, 46, 46>;
    case 2359816ull:
      return bundle<8, 8, 0, 9>;
    case 5055628ull:
      return bundle<12, 18, 18, 19>;
    case 2363980ull:
      return bundle<12, 9, 1, 9>;
    case 3706888ull:
      return bundle<8, 0, 9, 14>;
    case 12139392ull:
      return bundle<0, 46, 19, 46>;
    case 1360650ull:
      return bundle<10, 12, 12, 5>;
    case 2925641ull:
      return bundle<9, 17, 10, 11>;
    case 2671251ull:
      return bundle<19, 10, 12, 10>;
    case 3183370ull:
      return bundle<10, 12, 9, 12>;
    case 2691649ull:
      return bundle<1, 9, 17, 10>;
    case 2700463ull:
      return bundle<47, 18, 19, 10>;
    case 5279818ull:
      return bundle<10, 1, 9, 20>;
    case 311884ull:
      return bundle<12, 9, 12, 1>;
    case 3195692ull:
      return bundle<44, 12, 12, 12>;
    case 304497ull:
      return bundle<49, 21, 10, 1>;
    case 2702289ull:
      return bundle<17, 47, 19, 10>;
    case 3486349ull:
      return bundle<13, 10, 19, 13>;
    case 5166025ull:
      return bundle<9, 15, 45, 19>;
    case 3409133ull:
      return bundle<45, 19, 0, 13>;
    case 4797248ull:
      return bundle<0, 13, 19, 18>;
    case 3191441ull:
      return bundle<17, 10, 11, 12>;
    case 12108556ull:
      return bundle<12, 12, 12, 46>;
    case 299340ull:
      return bundle<12, 5, 9, 1>;
    case 12382785ull:
      return bundle<1, 9, 15, 47>;
    case 2097416ull:
      return bundle<8, 4, 0, 8>;
    case 13038537ull:
      return bundle<9, 15, 47, 49>;
    case 12663852ull:
      return bundle<44, 48, 19, 48>;
    case 2671370ull:
      return bundle<10, 12, 12, 10>;
    case 3187922ull:
      return bundle<18, 19, 10, 12>;
    case 3334924ull:
      return bundle<12, 12, 46, 12>;
    case 5174345ull:
      return bundle<9, 17, 47, 19>;
    case 3969096ull:
      return bundle<8, 1, 9, 15>;
    case 1081988ull:
      return bundle<4, 10, 8, 4>;
    case 12782640ull:
      return bundle<48, 48, 48, 48>;
    case 49164ull:
      return bundle<12, 0, 12, 0>;
    case 4908206ull:
      return bundle<46, 18, 46, 18>;
    case 5034003ull:
      return bundle<19, 0, 13, 19>;
    case 12139410ull:
      return bundle<18, 46, 19, 46>;
    case 2696397ull:
      return bundle<13, 19, 18, 10>;
    case 2671244ull:
      return bundle<12, 10, 12, 10>;
    case 2650762ull:
      return bundle<10, 10, 7, 10>;
    case 2364050ull:
      return bundle<18, 10, 1, 9>;
    case 5162220ull:
      return bundle<44, 19, 44, 19>;
    case 3355442ull:
      return bundle<50, 12, 51, 12>;
    case 3969100ull:
      return bundle<12, 1, 9, 15>;
    case 3355443ull:
      return bundle<51, 12, 51, 12>;
    case 3334958ull:
      return bundle<46, 12, 46, 12>;
    case 2696265ull:
      return bundle<9, 17, 18, 10>;
    case 5022538ull:
      return bundle<10, 13, 10, 19>;
    case 2409089ull:
      return bundle<1, 10, 12, 9>;
    case 11715372ull:
      return bundle<44, 12, 44, 44>;
    case 2675914ull:
      return bundle<10, 19, 13, 10>;
    case 12774318ull:
      return bundle<46, 46, 46, 48>;
    case 2409107ull:
      return bundle<19, 10, 12, 9>;
    case 5169678ull:
      return bundle<14, 8, 46, 19>;
    case 2702092ull:
      return bundle<12, 44, 19, 10>;
    case 2703368ull:
      return bundle<8, 0, 20, 10>;
    case 11584300ull:
      return bundle<44, 12, 12, 44>;
    case 3195521ull:
      return bundle<1, 10, 12, 12>;
    case 3187950ull:
      return bundle<46, 19, 10, 12>;
    case 12059886ull:
      return bundle<46, 19, 0, 46>;
    case 41618ull:
      return bundle<18, 10, 10, 0>;
    case 2658314ull:
      return bundle<10, 0, 9, 10>;
    case 3187337ull:
      return bundle<9, 10, 10, 12>;
    case 3195568ull:
      return bundle<48, 10, 12, 12>;
    case 5057490ull:
      return bundle<18, 47, 18, 19>;
    case 12395465ull:
      return bundle<9, 15, 18, 47>;
    case 80719ull:
      return bundle<15, 45, 19, 0>;
    case 2663633ull:
      return bundle<17, 19, 10, 10>;
    case 3186762ull:
      return bundle<10, 1, 10, 12>;
    case 3326732ull:
      return bundle<12, 12, 44, 12>;
    case 299787ull:
      return bundle<11, 12, 9, 1>;
    case 3981888ull:
      return bundle<0, 9, 12, 15>;
    case 1077900ull:
      return bundle<12, 10, 7, 4>;
    case 12249907ull:
      return bundle<51, 44, 46, 46>;
    case 3859694ull:
      return bundle<46, 19, 46, 14>;
    case 12247820ull:
      return bundle<12, 12, 46, 46>;
    case 3195527ull:
      return bundle<7, 10, 12, 12>;
    case 4793520ull:
      return bundle<48, 18, 18, 18>;
    case 12128833ull:
      return bundle<1, 9, 17, 46>;
    case 3969032ull:
      return bundle<8, 0, 9, 15>;
    case 2129924ull:
      return bundle<4, 0, 8, 8>;
    case 3146505ull:
      return bundle<9, 12, 0, 12>;
    case 2409226ull:
      return bundle<10, 12, 12, 9>;
    case 5708910ull:
      return bundle<46, 49, 49, 21>;
    case 2710639ull:
      return bundle<47, 49, 21, 10>;
    case 5178131ull:
      return bundle<19, 12, 48, 19>;
    case 2360064ull:
      return bundle<0, 12, 0, 9>;
    case 2663571ull:
      return bundle<19, 18, 10, 10>;
    case 2380556ull:
      return bundle<12, 12, 5, 9>;
    case 340618ull:
      return bundle<10, 10, 19, 1>;
    case 1622668ull:
      return bundle<12, 10, 12, 6>;
    case 4778899ull:
      return bundle<19, 46, 14, 18>;
    case 2663050ull:
      return bundle<10, 10, 10, 10>;
    case 3858944ull:
      return bundle<0, 8, 46, 14>;
    case 5170350ull:
      return bundle<46, 18, 46, 19>;
    case 3858451ull:
      return bundle<19, 0, 46, 14>;
    case 4799439ull:
      return bundle<15, 47, 19, 18>;
    case 3187347ull:
      return bundle<19, 10, 10, 12>;
    case 2130180ull:
      return bundle<4, 4, 8, 8>;
    case 2638220ull:
      return bundle<12, 6, 4, 10>;
    case 11858497ull:
      return bundle<1, 9, 15, 45>;
    case 4780609ull:
      return bundle<1, 9, 15, 18>;
    case 2097171ull:
      return bundle<19, 0, 0, 8>;
    case 9584640ull:
      return bundle<0, 0, 36, 36>;
    case 3965440ull:
      return bundle<0, 8, 8, 15>;
    case 3196145ull:
      return bundle<49, 19, 12, 12>;
    case 74990ull:
      return bundle<46, 19, 18, 0>;
    case 49740ull:
      return bundle<12, 9, 12, 0>;
    case 304275ull:
      return bundle<19, 18, 10, 1>;
    case 520ull:
      return bundle<8, 8, 0, 0>;
    case 21260ull:
      return bundle<12, 12, 5, 0>;
    case 2129925ull:
      return bundle<5, 0, 8, 8>;
    case 12117230ull:
      return bundle<46, 19, 14, 46>;
    case 11846412ull:
      return bundle<12, 12, 12, 45>;
    case 1262ull:
      return bundle<46, 19, 0, 0>;
    case 5172012ull:
      return bundle<44, 44, 46, 19>;
    case 11715340ull:
      return bundle<12, 12, 44, 44>;
    case 4900012ull:
      return bundle<44, 18, 44, 18>;
    case 2359946ull:
      return bundle<10, 10, 0, 9>;
    case 2818707ull:
      return bundle<19, 10, 48, 10>;
    case 11584659ull:
      return bundle<19, 18, 12, 44>;
    case 2696429ull:
      return bundle<45, 19, 18, 10>;
    case 12095562ull:
      return bundle<10, 1, 9, 46>;
    case 2626195ull:
      return bundle<19, 10, 1, 10>;
    case 2129920ull:
      return bundle<0, 0, 8, 8>;
    case 2363973ull:
      return bundle<5, 9, 1, 9>;
    case 4780809ull:
      return bundle<9, 12, 15, 18>;
    case 12635184ull:
      return bundle<48, 48, 12, 48>;
    case 2409162ull:
      return bundle<10, 11, 12, 9>;
    case 2671050ull:
      return bundle<10, 7, 12, 10>;
    case 5166060ull:
      return bundle<44, 15, 45, 19>;
    case 299274ull:
      return bundle<10, 4, 9, 1>;
    case 2700361ull:
      return bundle<9, 17, 19, 10>;
    case 11586348ull:
      return bundle<44, 44, 12, 44>;
    case 2364169ull:
      return bundle<9, 12, 1, 9>;
    case 4780620ull:
      return bundle<12, 9, 15, 18>;
    case 2409217ull:
      return bundle<1, 12, 12, 9>;
    case 3182604ull:
      return bundle<12, 0, 9, 12>;
    case 3197772ull:
      return bundle<12, 45, 12, 12>;
    case 12382784ull:
      return bundle<0, 9, 15, 47>;
    case 16906ull:
      return bundle<10, 8, 4, 0>;
    case 3195530ull:
      return bundle<10, 10, 12, 12>;
    case 13034441ull:
      return bundle<9, 15, 46, 49>;
    case 13036462ull:
      return bundle<46, 46, 46, 49>;
    case 5180334ull:
      return bundle<46, 46, 48, 19>;
    case 2663569ull:
      return bundle<17, 18, 10, 10>;
    case 2702156ull:
      return bundle<12, 45, 19, 10>;
    case 2154515ull:
      return bundle<19, 0, 14, 8>;
    case 2696304ull:
      return bundle<48, 17, 18, 10>;
    case 12357706ull:
      return bundle<10, 1, 9, 47>;
    case 3195594ull:
      return bundle<10, 11, 12, 12>;
    case 2540300ull:
      return bundle<12, 12, 44, 9>;
    case 620ull:
      return bundle<44, 9, 0, 0>;
    case 1876627ull:
      return bundle<19, 10, 10, 7>;
    case 459411ull:
      return bundle<19, 10, 48, 1>;
    case 1622666ull:
      return bundle<10, 10, 12, 6>;
    case 33290ull:
      return bundle<10, 8, 8, 0>;
    case 6896659ull:
      return bundle<19, 48, 19, 26>;
    case 3162886ull:
      return bundle<6, 12, 4, 12>;
    case 2710638ull:
      return bundle<46, 49, 21, 10>;
    case 1876626ull:
      return bundle<18, 10, 10, 7>;
    case 3150410ull:
      return bundle<10, 9, 1, 12>;
    case 2810953ull:
      return bundle<9, 17, 46, 10>;
    case 3187146ull:
      return bundle<10, 7, 10, 12>;
    case 12110732ull:
      return bundle<12, 46, 12, 46>;
    case 4788801ull:
      return bundle<1, 9, 17, 18>;
    case 3194892ull:
      return bundle<12, 0, 12, 12>;
    case 2662976ull:
      return bundle<0, 9, 10, 10>;
    case 3197740ull:
      return bundle<44, 44, 12, 12>;
    case 12108588ull:
      return bundle<44, 12, 12, 46>;
    case 5170094ull:
      return bundle<46, 14, 46, 19>;
    case 3195539ull:
      return bundle<19, 10, 12, 12>;
    case 1876748ull:
      return bundle<12, 12, 10, 7>;
    case 57358ull:
      return bundle<14, 0, 14, 0>;
    case 5686636ull:
      return bundle<44, 21, 44, 21>;
    case 12120640ull:
      return bundle<0, 9, 15, 46>;
    case 2366474ull:
      return bundle<10, 48, 1, 9>;
    case 3330953ull:
      return bundle<9, 14, 45, 12>;
    case 4113197ull:
      return bundle<45, 12, 44, 15>;
    case 3182592ull:
      return bundle<0, 0, 9, 12>;
    case 2710415ull:
      return bundle<15, 46, 21, 10>;
    case 304273ull:
      return bundle<17, 18, 10, 1>;
    case 11715820ull:
      return bundle<44, 19, 44, 44>;
    case 5053321ull:
      return bundle<9, 46, 17, 19>;
    case 2710479ull:
      return bundle<15, 47, 21, 10>;
    case 4778892ull:
      return bundle<12, 46, 14, 18>;
    case 49964ull:
      return bundle<44, 12, 12, 0>;
    case 11846803ull:
      return bundle<19, 18, 12, 45>;
    case 3343024ull:
      return bundle<48, 10, 48, 12>;
    case 3449683ull:
      return bundle<19, 13, 10, 13>;
    case 2628618ull:
      return bundle<10, 48, 1, 10>;
    case 2097161ull:
      return bundle<9, 0, 0, 8>;
    case 304338ull:
      return bundle<18, 19, 10, 1>;
    case 3186771ull:
      return bundle<19, 1, 10, 12>;
    case 2665425ull:
      return bundle<17, 47, 10, 10>;
    case 12782770ull:
      return bundle<50, 50, 48, 48>;
    case 304367ull:
      return bundle<47, 19, 10, 1>;
    case 4649537ull:
      return bundle<1, 9, 47, 17>;
    case 2700399ull:
      return bundle<47, 17, 19, 10>;
    case 5170322ull:
      return bundle<18, 18, 46, 19>;
    case 12354505ull:
      return bundle<9, 15, 8, 47>;
    case 2710472ull:
      return bundle<8, 47, 21, 10>;
    case 3338817ull:
      return bundle<1, 9, 47, 12>;
    case 4653871ull:
      return bundle<47, 12, 48, 17>;
    case 2699950ull:
      return bundle<46, 10, 19, 10>;
    case 2097924ull:
      return bundle<4, 12, 0, 8>;
    case 2665361ull:
      return bundle<17, 46, 10, 10>;
    case 2710610ull:
      return bundle<18, 49, 21, 10>;
    case 4760368ull:
      return bundle<48, 12, 10, 18>;
    case 1115274ull:
      return bundle<10, 18, 16, 4>;
    case 41232ull:
      return bundle<16, 4, 10, 0>;
    case 2138122ull:
      return bundle<10, 0, 10, 8>;
    case 33428ull:
      return bundle<20, 10, 8, 0>;
    case 58004ull:
      return bundle<20, 10, 14, 0>;
    case 4386830ull:
      return bundle<14, 0, 47, 16>;
    case 12919855ull:
      return bundle<47, 16, 18, 49>;
    case 1090113ull:
      return bundle<1, 9, 10, 4>;
    case 1065418ull:
      return bundle<10, 7, 4, 4>;
    case 12241708ull:
      return bundle<44, 44, 44, 46>;
    case 2626762ull:
      return bundle<10, 19, 1, 10>;
    case 3990024ull:
      return bundle<8, 8, 14, 15>;
    case 3859264ull:
      return bundle<0, 13, 46, 14>;
    case 2884364ull:
      return bundle<12, 12, 0, 11>;
    case 2364096ull:
      return bundle<0, 11, 1, 9>;
    case 5180204ull:
      return bundle<44, 44, 48, 19>;
    case 311955ull:
      return bundle<19, 10, 12, 1>;
    case 5279820ull:
      return bundle<12, 1, 9, 20>;
    case 11624462ull:
      return bundle<14, 0, 22, 44>;
    case 6474518ull:
      return bundle<22, 44, 44, 24>;
    case 2201132ull:
      return bundle<44, 24, 25, 8>;
    case 2195993ull:
      return bundle<25, 8, 24, 8>;
    case 5161870ull:
      return bundle<14, 14, 44, 19>;
    case 3196142ull:
      return bundle<46, 19, 12, 12>;
    case 12780300ull:
      return bundle<12, 12, 48, 48>;
    case 3226636ull:
      return bundle<12, 48, 19, 12>;
    case 299660ull:
      return bundle<12, 10, 9, 1>;
    case 11804814ull:
      return bundle<14, 2, 2, 45>;
    case 5802818ull:
      return bundle<2, 45, 8, 22>;
    case 34184ull:
      return bundle<8, 22, 8, 0>;
    case 11854729ull:
      return bundle<9, 14, 14, 45>;
    case 6396750ull:
      return bundle<14, 45, 25, 24>;
    case 6743577ull:
      return bundle<25, 24, 46, 25>;
    case 5050945ull:
      return bundle<1, 9, 17, 19>;
    case 5022547ull:
      return bundle<19, 13, 10, 19>;
    case 12382796ull:
      return bundle<12, 9, 15, 47>;
    case 12249900ull:
      return bundle<44, 44, 46, 46>;
    case 3197708ull:
      return bundle<12, 44, 12, 12>;
    case 12633328ull:
      return bundle<48, 19, 12, 48>;
    case 2626194ull:
      return bundle<18, 10, 1, 10>;
    case 4784906ull:
      return bundle<10, 12, 16, 18>;
    case 3187949ull:
      return bundle<45, 19, 10, 12>;
    case 4799536ull:
      return bundle<48, 48, 19, 18>;
    case 3703297ull:
      return bundle<1, 8, 8, 14>;
    case 3197836ull:
      return bundle<12, 46, 12, 12>;
    case 4799310ull:
      return bundle<14, 45, 19, 18>;
    case 3337100ull:
      return bundle<12, 46, 46, 12>;
    case 2138380ull:
      return bundle<12, 4, 10, 8>;
    case 4778880ull:
      return bundle<0, 46, 14, 18>;
    case 12895472ull:
      return bundle<48, 19, 12, 49>;
    case 4799374ull:
      return bundle<14, 46, 19, 18>;
    case 3198028ull:
      return bundle<12, 49, 12, 12>;
    case 2696339ull:
      return bundle<19, 18, 18, 10>;
    case 2699922ull:
      return bundle<18, 10, 19, 10>;
    case 3450065ull:
      return bundle<17, 19, 10, 13>;
    case 5165842ull:
      return bundle<18, 12, 45, 19>;
    case 12107794ull:
      return bundle<18, 0, 12, 46>;
    case 3226643ull:
      return bundle<19, 48, 19, 12>;
    case 4899628ull:
      return bundle<44, 12, 44, 18>;
    case 4375596ull:
      return bundle<44, 16, 44, 16>;
    case 4260880ull:
      return bundle<16, 16, 16, 16>;
    case 4244492ull:
      return bundle<12, 16, 12, 16>;
    case 3326730ull:
      return bundle<10, 12, 44, 12>;
    case 3212304ull:
      return bundle<16, 16, 16, 12>;
    case 3195694ull:
      return bundle<46, 12, 12, 12>;
    case 5694409ull:
      return bundle<9, 15, 46, 21>;
    case 11854400ull:
      return bundle<0, 9, 14, 45>;
    case 2408448ull:
      return bundle<0, 0, 12, 9>;
    case 2696428ull:
      return bundle<44, 19, 18, 10>;
    case 2700461ull:
      return bundle<45, 18, 19, 10>;
    case 2097160ull:
      return bundle<8, 0, 0, 8>;
    case 4799438ull:
      return bundle<14, 47, 19, 18>;
    case 2440082ull:
      return bundle<18, 46, 19, 9>;
    case 12325525ull:
      return bundle<21, 10, 1, 47>;
    case 2155758ull:
      return bundle<46, 19, 14, 8>;
    case 3187467ull:
      return bundle<11, 12, 10, 12>;
    case 5708750ull:
      return bundle<14, 47, 49, 21>;
    case 2401070ull:
      return bundle<46, 12, 10, 9>;
    case 2703946ull:
      return bundle<10, 9, 20, 10>;
    case 1360524ull:
      return bundle<12, 10, 12, 5>;
    case 80782ull:
      return bundle<14, 46, 19, 0>;
    case 11860814ull:
      return bundle<14, 45, 15, 45>;
    case 4908270ull:
      return bundle<46, 19, 46, 18>;
    case 12091392ull:
      return bundle<0, 0, 8, 46>;
    case 3175050ull:
      return bundle<10, 10, 7, 12>;
    case 2097484ull:
      return bundle<12, 5, 0, 8>;
    case 12625135ull:
      return bundle<47, 19, 10, 48>;
    case 5696428ull:
      return bundle<44, 46, 46, 21>;
    case 2925202ull:
      return bundle<18, 10, 10, 11>;
    case 3171018ull:
      return bundle<10, 11, 6, 12>;
    case 3146500ull:
      return bundle<4, 12, 0, 12>;
    case 295680ull:
      return bundle<0, 12, 8, 1>;
    case 12897356ull:
      return bundle<12, 49, 12, 49>;
    case 4909967ull:
      return bundle<15, 46, 46, 18>;
    case 13048783ull:
      return bundle<15, 47, 49, 49>;
    case 12897328ull:
      return bundle<48, 48, 12, 49>;
    case 11541450ull:
      return bundle<10, 47, 1, 44>;
    case 4496129ull:
      return bundle<1, 44, 9, 17>;
    case 11846897ull:
      return bundle<49, 19, 12, 45>;
    case 2626196ull:
      return bundle<20, 10, 1, 10>;
    case 37196ull:
      return bundle<12, 5, 9, 0>;
    case 2700115ull:
      return bundle<19, 13, 19, 10>;
    case 12133358ull:
      return bundle<46, 15, 18, 46>;
    case 304337ull:
      return bundle<17, 19, 10, 1>;
    case 2400330ull:
      return bundle<10, 1, 10, 9>;
    case 2646794ull:
      return bundle<10, 12, 6, 10>;
    case 13036428ull:
      return bundle<12, 46, 46, 49>;
    case 3449648ull:
      return bundle<48, 12, 10, 13>;
    case 5022512ull:
      return bundle<48, 12, 10, 19>;
    case 2680010ull:
      return bundle<10, 19, 14, 10>;
    case 3203726ull:
      return bundle<14, 10, 14, 12>;
    case 5022478ull:
      return bundle<14, 12, 10, 19>;
    case 1230026ull:
      return bundle<10, 19, 44, 4>;
    case 3226734ull:
      return bundle<46, 49, 19, 12>;
    case 2129932ull:
      return bundle<12, 0, 8, 8>;
    case 4770892ull:
      return bundle<12, 49, 12, 18>;
    case 2663663ull:
      return bundle<47, 19, 10, 10>;
    case 2702380ull:
      return bundle<44, 48, 19, 10>;
    case 12897068ull:
      return bundle<44, 44, 12, 49>;
    case 12120641ull:
      return bundle<1, 9, 15, 46>;
    case 4907822ull:
      return bundle<46, 12, 46, 18>;
    case 2710414ull:
      return bundle<14, 46, 21, 10>;
    case 2364170ull:
      return bundle<10, 12, 1, 9>;
    case 11846346ull:
      return bundle<10, 11, 12, 45>;
    case 49420ull:
      return bundle<12, 4, 12, 0>;
    case 5024657ull:
      return bundle<17, 46, 10, 19>;
    case 12625098ull:
      return bundle<10, 19, 10, 48>;
    case 3189770ull:
      return bundle<10, 48, 10, 12>;
    case 303177ull:
      return bundle<9, 1, 10, 1>;
    case 2129994ull:
      return bundle<10, 1, 8, 8>;
    case 12116488ull:
      return bundle<8, 8, 14, 46>;
    case 5057359ull:
      return bundle<15, 45, 18, 19>;
    case 1639052ull:
      return bundle<12, 10, 16, 6>;
    case 2675088ull:
      return bundle<16, 6, 13, 10>;
    case 2642573ull:
      return bundle<13, 10, 5, 10>;
    case 4461189ull:
      return bundle<5, 10, 1, 17>;
    case 296001ull:
      return bundle<1, 17, 8, 1>;
    case 3220718ull:
      return bundle<46, 19, 18, 12>;
    case 12625132ull:
      return bundle<44, 19, 10, 48>;
    case 49228ull:
      return bundle<12, 1, 12, 0>;
    case 5053385ull:
      return bundle<9, 47, 17, 19>;
    case 1089932ull:
      return bundle<12, 6, 10, 4>;
    case 304364ull:
      return bundle<44, 19, 10, 1>;
    case 4903884ull:
      return bundle<12, 15, 45, 18>;
    case 5170349ull:
      return bundle<45, 18, 46, 19>;
    case 2702208ull:
      return bundle<0, 46, 19, 10>;
    case 2670675ull:
      return bundle<19, 1, 12, 10>;
    case 1876620ull:
      return bundle<12, 10, 10, 7>;
    case 2411340ull:
      return bundle<12, 45, 12, 9>;
    case 11717422ull:
      return bundle<46, 44, 44, 44>;
    case 11725742ull:
      return bundle<46, 46, 46, 44>;
    case 3408467ull:
      return bundle<19, 9, 0, 13>;
    case 3171082ull:
      return bundle<10, 12, 6, 12>;
    case 2815049ull:
      return bundle<9, 17, 47, 10>;
    case 5022383ull:
      return bundle<47, 10, 10, 19>;
    case 2626117ull:
      return bundle<5, 9, 1, 10>;
    case 2101889ull:
      return bundle<1, 10, 1, 8>;
    case 5694344ull:
      return bundle<8, 14, 46, 21>;
    case 11614986ull:
      return bundle<10, 44, 19, 44>;
    case 2818866ull:
      return bundle<50, 12, 48, 10>;
    case 3186800ull:
      return bundle<48, 1, 10, 12>;
    case 5035210ull:
      return bundle<10, 19, 13, 19>;
    case 2702099ull:
      return bundle<19, 44, 19, 10>;
    case 13169417ull:
      return bundle<9, 12, 15, 50>;
    case 11583506ull:
      return bundle<18, 0, 12, 44>;
    case 5171980ull:
      return bundle<12, 44, 46, 19>;
    case 12247854ull:
      return bundle<46, 12, 46, 46>;
    case 3703296ull:
      return bundle<0, 8, 8, 14>;
    case 2679438ull:
      return bundle<14, 10, 14, 10>;
    case 11856718ull:
      return bundle<14, 45, 14, 45>;
    case 12241710ull:
      return bundle<46, 44, 44, 46>;
    case 1614602ull:
      return bundle<10, 12, 10, 6>;
    case 4778888ull:
      return bundle<8, 46, 14, 18>;
    case 2642572ull:
      return bundle<12, 10, 5, 10>;
    case 12243913ull:
      return bundle<9, 15, 45, 46>;
    case 5708686ull:
      return bundle<14, 46, 49, 21>;
    case 5279856ull:
      return bundle<48, 1, 9, 20>;
    case 2408521ull:
      return bundle<9, 1, 12, 9>;
    case 4799311ull:
      return bundle<15, 45, 19, 18>;
    case 2551882ull:
      return bundle<10, 1, 47, 9>;
    case 5050991ull:
      return bundle<47, 9, 17, 19>;
    case 2380554ull:
      return bundle<10, 12, 5, 9>;
    case 33284ull:
      return bundle<4, 8, 8, 0>;
    case 1097994ull:
      return bundle<10, 4, 12, 4>;
    case 2187820ull:
      return bundle<44, 8, 22, 8>;
    case 2359830ull:
      return bundle<22, 8, 0, 9>;
    case 3727936ull:
      return bundle<0, 9, 14, 14>;
    case 6738830ull:
      return bundle<14, 14, 45, 25>;
    case 12158573ull:
      return bundle<45, 25, 24, 46>;
    case 79023ull:
      return bundle<47, 18, 19, 0>;
    case 2663662ull:
      return bundle<46, 19, 10, 10>;
    case 4489857ull:
      return bundle<1, 10, 8, 17>;
    case 2671688ull:
      return bundle<8, 17, 12, 10>;
    case 5799981ull:
      return bundle<45, 0, 8, 22>;
    case 2295176ull:
      return bundle<8, 22, 48, 8>;
    case 6349360ull:
      return bundle<48, 8, 14, 24>;
    case 6747662ull:
      return bundle<14, 24, 47, 25>;
    case 184462ull:
      return bundle<14, 2, 45, 0>;
    case 2364079ull:
      return bundle<47, 10, 1, 9>;
    case 3187338ull:
      return bundle<10, 10, 10, 12>;
    case 3337102ull:
      return bundle<14, 46, 46, 12>;
    case 12121262ull:
      return bundle<46, 18, 15, 46>;
    case 3187484ull:
      return bundle<28, 12, 10, 12>;
    case 4496321ull:
      return bundle<1, 47, 9, 17>;
    case 3461779ull:
      return bundle<19, 10, 13, 13>;
    case 2663178ull:
      return bundle<10, 12, 10, 10>;
    case 299788ull:
      return bundle<12, 12, 9, 1>;
    case 11717523ull:
      return bundle<19, 46, 44, 44>;
    case 304495ull:
      return bundle<47, 21, 10, 1>;
    case 11576270ull:
      return bundle<14, 15, 10, 44>;
    case 12139436ull:
      return bundle<44, 46, 19, 46>;
    case 2638282ull:
      return bundle<10, 7, 4, 10>;
    case 2671250ull:
      return bundle<18, 10, 12, 10>;
    case 5057324ull:
      return bundle<44, 44, 18, 19>;
    case 11724014ull:
      return bundle<46, 19, 46, 44>;
    case 4645441ull:
      return bundle<1, 9, 46, 17>;
    case 5057358ull:
      return bundle<14, 45, 18, 19>;
    case 4195332ull:
      return bundle<4, 16, 0, 16>;
    case 2138375ull:
      return bundle<7, 4, 10, 8>;
    case 4903917ull:
      return bundle<45, 15, 45, 18>;
    case 2710478ull:
      return bundle<14, 47, 21, 10>;
    case 11623189ull:
      return bundle<21, 44, 21, 44>;
    case 4113289ull:
      return bundle<9, 14, 44, 15>;
    case 49152ull:
      return bundle<0, 0, 12, 0>;
    case 11797714ull:
      return bundle<18, 19, 0, 45>;
    case 5172032ull:
      return bundle<0, 45, 46, 19>;
    case 2130188ull:
      return bundle<12, 4, 8, 8>;
    case 3146899ull:
      return bundle<19, 18, 0, 12>;
    case 3345420ull:
      return bundle<12, 48, 48, 12>;
    case 5545034ull:
      return bundle<10, 49, 9, 21>;
    case 12582912ull:
      return bundle<0, 0, 0, 48>;
    case 566026ull:
      return bundle<10, 12, 10, 2>;
    case 3186826ull:
      return bundle<10, 2, 10, 12>;
    case 13034440ull:
      return bundle<8, 15, 46, 49>;
    case 12889039ull:
      return bundle<15, 47, 10, 49>;
    case 12118920ull:
      return bundle<8, 46, 14, 46>;
    case 3859200ull:
      return bundle<0, 12, 46, 14>;
    case 5057487ull:
      return bundle<15, 47, 18, 19>;
    case 1024ull:
      return bundle<0, 16, 0, 0>;
    case 3261194ull:
      return bundle<10, 12, 28, 12>;
    case 2138890ull:
      return bundle<10, 12, 10, 8>;
    case 3187210ull:
      return bundle<10, 8, 10, 12>;
    case 574218ull:
      return bundle<10, 12, 12, 2>;
    case 4243596ull:
      return bundle<12, 2, 12, 16>;
    case 4195340ull:
      return bundle<12, 16, 0, 16>;
    case 2690048ull:
      return bundle<0, 48, 16, 10>;
    case 2695824ull:
      return bundle<16, 10, 18, 10>;
    case 3187760ull:
      return bundle<48, 16, 10, 12>;
    case 3226572ull:
      return bundle<12, 47, 19, 12>;
    case 4795343ull:
      return bundle<15, 47, 18, 18>;
    case 5174035ull:
      return bundle<19, 12, 47, 19>;
    case 780ull:
      return bundle<12, 12, 0, 0>;
    case 2671854ull:
      return bundle<46, 19, 12, 10>;
    case 3187468ull:
      return bundle<12, 12, 10, 12>;
    case 12663826ull:
      return bundle<18, 48, 19, 48>;
    case 2626186ull:
      return bundle<10, 10, 1, 10>;
    case 1155848ull:
      return bundle<8, 12, 26, 4>;
    case 11614995ull:
      return bundle<19, 44, 19, 44>;
    case 11576684ull:
      return bundle<44, 21, 10, 44>;
    case 11715470ull:
      return bundle<14, 14, 44, 44>;
    case 2696300ull:
      return bundle<44, 17, 18, 10>;
    case 11596680ull:
      return bundle<8, 14, 15, 44>;
    case 12118931ull:
      return bundle<19, 46, 14, 46>;
    case 5180428ull:
      return bundle<12, 48, 48, 19>;
    case 11584722ull:
      return bundle<18, 19, 12, 44>;
    case 3337132ull:
      return bundle<44, 46, 46, 12>;
    case 77842ull:
      return bundle<18, 0, 19, 0>;
    case 2285582ull:
      return bundle<14, 0, 46, 8>;
    case 78382ull:
      return bundle<46, 8, 19, 0>;
    case 74926ull:
      return bundle<46, 18, 18, 0>;
    case 2097415ull:
      return bundle<7, 4, 0, 8>;
    case 3197900ull:
      return bundle<12, 47, 12, 12>;
    case 12372812ull:
      return bundle<12, 45, 12, 47>;
    case 58606ull:
      return bundle<46, 19, 14, 0>;
    case 3670792ull:
      return bundle<8, 12, 0, 14>;
    case 2ull:
      return bundle<2, 0, 0, 0>;
    case 9586944ull:
      return bundle<0, 36, 36, 36>;
    case 5694408ull:
      return bundle<8, 15, 46, 21>;
    case 3178508ull:
      return bundle<12, 0, 8, 12>;
    case 11985792ull:
      return bundle<0, 14, 46, 45>;
    case 4795246ull:
      return bundle<46, 45, 18, 18>;
    case 3162758ull:
      return bundle<6, 10, 4, 12>;
    case 2114308ull:
      return bundle<4, 12, 4, 8>;
    case 2710641ull:
      return bundle<49, 49, 21, 10>;
    case 3330827ull:
      return bundle<11, 12, 45, 12>;
    case 37677ull:
      return bundle<45, 12, 9, 0>;
    case 4912073ull:
      return bundle<9, 15, 47, 18>;
    case 3327212ull:
      return bundle<44, 19, 44, 12>;
    case 3226514ull:
      return bundle<18, 46, 19, 12>;
    case 2547786ull:
      return bundle<10, 1, 46, 9>;
    case 4778893ull:
      return bundle<13, 46, 14, 18>;
    case 1098380ull:
      return bundle<12, 10, 12, 4>;
    case 5696335ull:
      return bundle<15, 45, 46, 21>;
    case 2113799ull:
      return bundle<7, 4, 4, 8>;
    case 2710640ull:
      return bundle<48, 49, 21, 10>;
    case 2667338ull:
      return bundle<10, 13, 11, 10>;
    case 2678828ull:
      return bundle<44, 0, 14, 10>;
    case 3179150ull:
      return bundle<14, 10, 8, 12>;
    case 3711752ull:
      return bundle<8, 12, 10, 14>;
    case 13034378ull:
      return bundle<10, 14, 46, 49>;
    case 3198156ull:
      return bundle<12, 51, 12, 12>;
    case 1073930ull:
      return bundle<10, 12, 6, 4>;
    case 12363120ull:
      return bundle<48, 21, 10, 47>;
    case 11846419ull:
      return bundle<19, 12, 12, 45>;
    case 556ull:
      return bundle<44, 8, 0, 0>;
    case 38126ull:
      return bundle<46, 19, 9, 0>;
    case 2138374ull:
      return bundle<6, 4, 10, 8>;
    case 306133ull:
      return bundle<21, 47, 10, 1>;
    case 4121747ull:
      return bundle<19, 18, 46, 15>;
    case 3711276ull:
      return bundle<44, 4, 10, 14>;
    case 2139018ull:
      return bundle<10, 14, 10, 8>;
    case 2408467ull:
      return bundle<19, 0, 12, 9>;
    case 3859020ull:
      return bundle<12, 9, 46, 14>;
    case 304496ull:
      return bundle<48, 21, 10, 1>;
    case 2681802ull:
      return bundle<10, 47, 14, 10>;
    case 49171ull:
      return bundle<19, 0, 12, 0>;
    case 2364078ull:
      return bundle<46, 10, 1, 9>;
    case 12395468ull:
      return bundle<12, 15, 18, 47>;
    case 62017ull:
      return bundle<1, 9, 15, 0>;
    case 1352138ull:
      return bundle<10, 7, 10, 5>;
    case 12091404ull:
      return bundle<12, 0, 8, 46>;
    case 3859374ull:
      return bundle<46, 14, 46, 14>;
    case 5698504ull:
      return bundle<8, 15, 47, 21>;
    case 2138186ull:
      return bundle<10, 1, 10, 8>;
    case 1098124ull:
      return bundle<12, 6, 12, 4>;
    case 5057486ull:
      return bundle<14, 47, 18, 19>;
    case 5708687ull:
      return bundle<15, 46, 49, 21>;
    case 3187921ull:
      return bundle<17, 19, 10, 12>;
    case 5685909ull:
      return bundle<21, 10, 44, 21>;
    case 2401518ull:
      return bundle<46, 19, 10, 9>;
    case 2658378ull:
      return bundle<10, 1, 9, 10>;
    case 3195667ull:
      return bundle<19, 12, 12, 12>;
    case 3215882ull:
      return bundle<10, 8, 17, 12>;
    case 4912076ull:
      return bundle<12, 15, 47, 18>;
    case 2815345ull:
      return bundle<49, 21, 47, 10>;
    case 5161934ull:
      return bundle<14, 15, 44, 19>;
    case 2812693ull:
      return bundle<21, 44, 46, 10>;
    case 5174217ull:
      return bundle<9, 15, 47, 19>;
    case 3220719ull:
      return bundle<47, 19, 18, 12>;
    case 12135308ull:
      return bundle<12, 46, 18, 46>;
    case 2700460ull:
      return bundle<44, 18, 19, 10>;
    case 3187594ull:
      return bundle<10, 14, 10, 12>;
    case 2363921ull:
      return bundle<17, 8, 1, 9>;
    case 2673582ull:
      return bundle<46, 46, 12, 10>;
    case 5280396ull:
      return bundle<12, 10, 9, 20>;
    case 16842ull:
      return bundle<10, 7, 4, 0>;
    case 2401041ull:
      return bundle<17, 12, 10, 9>;
    case 2363978ull:
      return bundle<10, 9, 1, 9>;
    case 3859219ull:
      return bundle<19, 12, 46, 14>;
    case 12111881ull:
      return bundle<9, 0, 13, 46>;
    case 4117385ull:
      return bundle<9, 14, 45, 15>;
    case 12363121ull:
      return bundle<49, 21, 10, 47>;
    case 1065354ull:
      return bundle<10, 6, 4, 4>;
    case 3337133ull:
      return bundle<45, 46, 46, 12>;
    case 4121838ull:
      return bundle<46, 19, 46, 15>;
    case 12239817ull:
      return bundle<9, 15, 44, 46>;
    case 2638598ull:
      return bundle<6, 12, 4, 10>;
    case 5022382ull:
      return bundle<46, 10, 10, 19>;
    case 11717484ull:
      return bundle<44, 45, 44, 44>;
    case 5169970ull:
      return bundle<50, 12, 46, 19>;
    case 80812ull:
      return bundle<44, 46, 19, 0>;
    case 3350547ull:
      return bundle<19, 0, 50, 12>;
    case 3711792ull:
      return bundle<48, 12, 10, 14>;
    case 4760458ull:
      return bundle<10, 14, 10, 18>;
    case 3204234ull:
      return bundle<10, 18, 14, 12>;
    case 1090506ull:
      return bundle<10, 15, 10, 4>;
    case 2663793ull:
      return bundle<49, 21, 10, 10>;
    case 12128832ull:
      return bundle<0, 9, 17, 46>;
    case 188942ull:
      return bundle<14, 8, 46, 0>;
    case 77870ull:
      return bundle<46, 0, 19, 0>;
    case 2700398ull:
      return bundle<46, 17, 19, 10>;
    case 80718ull:
      return bundle<14, 45, 19, 0>;
    case 12780336ull:
      return bundle<48, 12, 48, 48>;
    case 2710446ull:
      return bundle<46, 46, 21, 10>;
    case 2159169ull:
      return bundle<1, 9, 15, 8>;
    case 5698063ull:
      return bundle<15, 8, 47, 21>;
    default:
      return nullptr;
  }
}
Step choose6(uint64_t key) {
  switch (key) {
    case 14129865546ull:
      return bundle<10, 13, 10, 13, 10, 13>;
    case 47994555180ull:
      return bundle<44, 44, 44, 44, 44, 44>;
    case 10958197389ull:
      return bundle<13, 10, 13, 10, 13, 10>;
    case 13693551408ull:
      return bundle<48, 12, 48, 12, 48, 12>;
    case 18425881841ull:
      return bundle<49, 19, 10, 17, 10, 17>;
    case 49723030419ull:
      return bundle<19, 46, 19, 46, 19, 46>;
    case 2155389608ull:
      return bundle<40, 10, 10, 30, 0, 2>;
    case 8590460810ull:
      return bundle<10, 30, 0, 2, 0, 8>;
    case 8726249600ull:
      return bundle<0, 2, 0, 8, 8, 8>;
    case 10773103104ull:
      return bundle<0, 8, 8, 8, 2, 10>;
    case 10840711688ull:
      return bundle<8, 8, 2, 10, 6, 10>;
    case 8726798978ull:
      return bundle<2, 10, 6, 10, 8, 8>;
    case 2418049670ull:
      return bundle<6, 10, 8, 8, 16, 2>;
    case 330900398ull:
      return bundle<46, 14, 18, 46, 19, 0>;
    case 50753442453ull:
      return bundle<21, 10, 1, 9, 17, 47>;
    case 52357679916ull:
      return bundle<44, 44, 44, 48, 48, 48>;
    case 54539267120ull:
      return bundle<48, 48, 50, 50, 50, 50>;
    case 13089424140ull:
      return bundle<12, 12, 12, 12, 12, 12>;
    case 13099385650ull:
      return bundle<50, 12, 12, 50, 12, 12>;
    case 18404910345ull:
      return bundle<9, 20, 10, 1, 9, 17>;
    case 54538734636ull:
      return bundle<44, 48, 48, 48, 50, 50>;
    case 54539267250ull:
      return bundle<50, 50, 50, 50, 50, 50>;
    case 13726960780ull:
      return bundle<12, 50, 12, 12, 50, 12>;
    case 47457553164ull:
      return bundle<12, 44, 12, 44, 12, 44>;
    case 13693551404ull:
      return bundle<44, 12, 48, 12, 48, 12>;
    case 48053289776ull:
      return bundle<48, 12, 48, 12, 48, 44>;
    case 9683157569ull:
      return bundle<1, 9, 20, 10, 1, 9>;
    case 18404910446ull:
      return bundle<46, 21, 10, 1, 9, 17>;
    case 11983425610ull:
      return bundle<10, 1, 9, 17, 10, 11>;
    case 11024994964ull:
      return bundle<20, 10, 1, 9, 17, 10>;
    case 11061097615ull:
      return bundle<15, 18, 47, 18, 19, 10>;
    case 1246793802ull:
      return bundle<10, 1, 9, 20, 10, 1>;
    case 13055861514ull:
      return bundle<10, 12, 10, 12, 10, 12>;
    case 11068576321ull:
      return bundle<1, 9, 17, 47, 19, 10>;
    case 13963809737ull:
      return bundle<9, 15, 45, 19, 0, 13>;
    case 19649529069ull:
      return bundle<45, 19, 0, 13, 19, 18>;
    case 13072142913ull:
      return bundle<1, 9, 17, 10, 11, 12>;
    case 1226097418ull:
      return bundle<10, 12, 12, 5, 9, 1>;
    case 15183413760ull:
      return bundle<0, 8, 8, 0, 9, 14>;
    case 13089424172ull:
      return bundle<44, 12, 12, 12, 12, 12>;
    case 21194117194ull:
      return bundle<10, 1, 9, 17, 47, 19>;
    case 13659849484ull:
      return bundle<12, 12, 12, 12, 46, 12>;
    case 21160038473ull:
      return bundle<9, 1, 9, 15, 45, 19>;
    case 21178017006ull:
      return bundle<46, 19, 46, 19, 46, 19>;
    case 21211579632ull:
      return bundle<48, 19, 48, 19, 48, 19>;
    case 136315144ull:
      return bundle<8, 4, 0, 8, 8, 0>;
    case 53405847625ull:
      return bundle<9, 1, 9, 15, 47, 49>;
    case 11044442131ull:
      return bundle<19, 0, 13, 19, 18, 10>;
    case 11075326610ull:
      return bundle<18, 10, 1, 9, 20, 10>;
    case 13743895346ull:
      return bundle<50, 12, 51, 12, 51, 12>;
    case 1277477505ull:
      return bundle<1, 10, 12, 9, 12, 1>;
    case 16257434188ull:
      return bundle<12, 9, 12, 1, 9, 15>;
    case 13659988748ull:
      return bundle<12, 12, 46, 12, 46, 12>;
    case 8591016580ull:
      return bundle<4, 10, 8, 4, 0, 8>;
    case 10888454802ull:
      return bundle<18, 10, 10, 0, 9, 10>;
    case 13055332362ull:
      return bundle<10, 0, 9, 10, 10, 12>;
    case 18404910449ull:
      return bundle<49, 21, 10, 1, 9, 17>;
    case 5573223049ull:
      return bundle<9, 10, 10, 12, 12, 5>;
    case 16257421644ull:
      return bundle<12, 5, 9, 1, 9, 15>;
    case 20715480009ull:
      return bundle<9, 15, 18, 47, 18, 19>;
    case 20619279183ull:
      return bundle<15, 45, 19, 0, 13, 19>;
    case 1227928209ull:
      return bundle<17, 10, 11, 12, 9, 1>;
    case 16257422091ull:
      return bundle<11, 12, 9, 1, 9, 15>;
    case 13057731538ull:
      return bundle<18, 47, 18, 19, 10, 12>;
    case 13039084754ull:
      return bundle<18, 19, 10, 12, 9, 12>;
    case 50771824716ull:
      return bundle<12, 1, 9, 15, 18, 47>;
    case 13088879242ull:
      return bundle<10, 10, 7, 10, 12, 12>;
    case 49679700629ull:
      return bundle<21, 10, 1, 9, 17, 46>;
    case 16257155584ull:
      return bundle<0, 8, 8, 0, 9, 15>;
    case 10960544586ull:
      return bundle<10, 13, 10, 19, 13, 10>;
    case 14280086730ull:
      return bundle<10, 19, 13, 10, 19, 13>;
    case 12888085258ull:
      return bundle<10, 12, 9, 12, 0, 12>;
    case 11102778313ull:
      return bundle<9, 15, 47, 49, 21, 10>;
    case 9683164271ull:
      return bundle<47, 49, 21, 10, 1, 9>;
    case 9666822921ull:
      return bundle<9, 12, 0, 12, 0, 9>;
    case 16309814016ull:
      return bundle<0, 12, 0, 9, 12, 15>;
    case 9868190958ull:
      return bundle<46, 19, 10, 12, 12, 9>;
    case 9682862858ull:
      return bundle<10, 12, 12, 9, 1, 9>;
    case 10909987648ull:
      return bundle<0, 13, 19, 18, 10, 10>;
    case 6646448787ull:
      return bundle<19, 10, 12, 10, 12, 6>;
    case 19574373266ull:
      return bundle<18, 46, 19, 46, 14, 18>;
    case 21177625491ull:
      return bundle<19, 46, 14, 18, 46, 19>;
    case 15804218258ull:
      return bundle<18, 46, 19, 0, 46, 14>;
    case 49697972243ull:
      return bundle<19, 0, 46, 14, 18, 46>;
    case 50719887948ull:
      return bundle<12, 9, 1, 9, 15, 47>;
    case 19658502721ull:
      return bundle<1, 9, 15, 47, 19, 18>;
    case 51871038508ull:
      return bundle<44, 48, 19, 48, 19, 48>;
    case 10806149772ull:
      return bundle<12, 10, 12, 6, 4, 10>;
    case 4431823244ull:
      return bundle<12, 6, 4, 10, 8, 4>;
    case 49697973486ull:
      return bundle<46, 19, 46, 14, 18, 46>;
    case 330625601ull:
      return bundle<1, 9, 15, 45, 19, 0>;
    case 8590015378ull:
      return bundle<18, 46, 19, 0, 0, 8>;
    case 15806234643ull:
      return bundle<19, 0, 0, 8, 46, 14>;
    case 37086701730ull:
      return bundle<34, 34, 34, 34, 34, 34>;
    case 9665806340ull:
      return bundle<4, 0, 8, 8, 0, 9>;
    case 20120662593ull:
      return bundle<1, 9, 15, 18, 47, 18>;
    case 13091412910ull:
      return bundle<46, 46, 49, 19, 12, 12>;
    case 87081607ull:
      return bundle<7, 10, 12, 12, 5, 0>;
    case 8724173580ull:
      return bundle<12, 12, 5, 0, 8, 8>;
    case 9665806341ull:
      return bundle<5, 0, 8, 8, 0, 9>;
    case 15809307790ull:
      return bundle<14, 18, 46, 19, 46, 14>;
    case 2130180ull:
      return bundle<4, 4, 8, 8, 0, 0>;
    case 5170318ull:
      return bundle<14, 18, 46, 19, 0, 0>;
    case 50176123660ull:
      return bundle<12, 12, 46, 46, 46, 46>;
    case 48522904817ull:
      return bundle<49, 19, 12, 12, 12, 45>;
    case 21235428270ull:
      return bundle<46, 46, 46, 46, 49, 19>;
    case 4415079178ull:
      return bundle<10, 12, 12, 10, 7, 4>;
    case 9867703471ull:
      return bundle<47, 18, 19, 10, 12, 9>;
    case 11067770003ull:
      return bundle<19, 18, 12, 44, 19, 10>;
    case 1247222894ull:
      return bundle<46, 49, 49, 21, 10, 1>;
    case 49723024302ull:
      return bundle<46, 14, 18, 46, 19, 46>;
    case 9683150061ull:
      return bundle<45, 19, 18, 10, 1, 9>;
    case 11043901514ull:
      return bundle<10, 1, 9, 17, 18, 10>;
    case 9867928649ull:
      return bundle<9, 17, 10, 11, 12, 9>;
    case 11044574188ull:
      return bundle<44, 15, 45, 19, 18, 10>;
    case 21626135699ull:
      return bundle<19, 18, 10, 1, 9, 20>;
    case 16257421578ull:
      return bundle<10, 4, 9, 1, 9, 15>;
    case 203735699ull:
      return bundle<19, 10, 12, 9, 12, 0>;
    case 201376332ull:
      return bundle<12, 9, 12, 0, 12, 0>;
    case 9683637002ull:
      return bundle<10, 12, 9, 12, 1, 9>;
    case 19581375241ull:
      return bundle<9, 12, 1, 9, 15, 18>;
    case 20120662604ull:
      return bundle<12, 9, 15, 18, 47, 18>;
    case 13035945996ull:
      return bundle<12, 0, 12, 0, 9, 12>;
    case 20104012974ull:
      return bundle<46, 18, 46, 18, 46, 18>;
    case 21175001107ull:
      return bundle<19, 0, 14, 8, 46, 19>;
    case 9682862794ull:
      return bundle<10, 11, 12, 9, 1, 9>;
    case 48572404300ull:
      return bundle<12, 9, 1, 9, 15, 45>;
    case 13089154121ull:
      return bundle<9, 17, 10, 11, 12, 12>;
    case 10405069514ull:
      return bundle<10, 11, 12, 12, 44, 9>;
    case 2540300ull:
      return bundle<12, 12, 44, 9, 0, 0>;
    case 8724152840ull:
      return bundle<8, 8, 0, 0, 8, 8>;
    case 49397294222ull:
      return bundle<14, 18, 46, 19, 0, 46>;
    case 10941446924ull:
      return bundle<12, 44, 19, 10, 12, 10>;
    case 8724169226ull:
      return bundle<10, 8, 4, 0, 8, 8>;
    case 10857522323ull:
      return bundle<19, 18, 10, 10, 7, 10>;
    case 10941931594ull:
      return bundle<10, 1, 10, 12, 12, 10>;
    case 13626426156ull:
      return bundle<44, 12, 44, 12, 44, 12>;
    case 9683164270ull:
      return bundle<46, 49, 21, 10, 1, 9>;
    case 11513663562ull:
      return bundle<10, 1, 9, 17, 46, 10>;
    case 47457553196ull:
      return bundle<44, 44, 12, 44, 12, 44>;
    case 49543423342ull:
      return bundle<46, 21, 10, 1, 9, 46>;
    case 10907550346ull:
      return bundle<10, 10, 0, 9, 10, 10>;
    case 9868153418ull:
      return bundle<10, 9, 1, 12, 12, 9>;
    case 13088891456ull:
      return bundle<0, 9, 10, 10, 12, 12>;
    case 13055376337ull:
      return bundle<17, 47, 19, 10, 10, 12>;
    case 49646141960ull:
      return bundle<8, 8, 0, 9, 15, 46>;
    case 11075329034ull:
      return bundle<10, 48, 1, 9, 20, 10>;
    case 13643583496ull:
      return bundle<8, 0, 9, 14, 45, 12>;
    case 16847655817ull:
      return bundle<9, 14, 45, 12, 44, 15>;
    case 21160182573ull:
      return bundle<45, 12, 44, 15, 45, 19>;
    case 19582193664ull:
      return bundle<0, 0, 9, 12, 15, 18>;
    case 20120662793ull:
      return bundle<9, 12, 15, 18, 47, 18>;
    case 49596646156ull:
      return bundle<12, 12, 12, 12, 12, 46>;
    case 20698402890ull:
      return bundle<10, 1, 9, 46, 17, 19>;
    case 52289522476ull:
      return bundle<44, 44, 44, 44, 44, 48>;
    case 47986164524ull:
      return bundle<44, 12, 44, 12, 44, 44>;
    case 21177625484ull:
      return bundle<12, 46, 14, 18, 46, 19>;
    case 13097943852ull:
      return bundle<44, 12, 44, 44, 12, 12>;
    case 11068032147ull:
      return bundle<19, 18, 12, 45, 19, 10>;
    case 10941446988ull:
      return bundle<12, 45, 19, 10, 12, 10>;
    case 20572316490ull:
      return bundle<10, 13, 10, 13, 10, 19>;
    case 14129902221ull:
      return bundle<13, 10, 19, 13, 10, 13>;
    case 20572316499ull:
      return bundle<19, 13, 10, 13, 10, 19>;
    case 9867631626ull:
      return bundle<10, 48, 1, 10, 12, 9>;
    case 9750758026ull:
      return bundle<10, 10, 12, 12, 5, 9>;
    case 13053014666ull:
      return bundle<10, 10, 19, 1, 10, 12>;
    case 10917581377ull:
      return bundle<1, 9, 17, 47, 10, 10>;
    case 1395174353ull:
      return bundle<17, 47, 10, 10, 19, 1>;
    case 9867629203ull:
      return bundle<19, 10, 1, 10, 12, 9>;
    case 9682834188ull:
      return bundle<12, 12, 5, 9, 1, 9>;
    case 10756897745ull:
      return bundle<17, 47, 19, 10, 1, 10>;
    case 1246688329ull:
      return bundle<9, 17, 47, 19, 10, 1>;
    case 13052978415ull:
      return bundle<47, 19, 10, 1, 10, 12>;
    case 16242442249ull:
      return bundle<9, 0, 0, 8, 8, 15>;
    case 19044504213ull:
      return bundle<21, 10, 1, 9, 47, 17>;
    case 11060834881ull:
      return bundle<1, 9, 47, 17, 19, 10>;
    case 50604052552ull:
      return bundle<8, 1, 9, 15, 8, 47>;
    case 11102094281ull:
      return bundle<9, 15, 8, 47, 21, 10>;
    case 9683164104ull:
      return bundle<8, 47, 21, 10, 1, 9>;
    case 13675795093ull:
      return bundle<21, 10, 1, 9, 47, 12>;
    case 19062256193ull:
      return bundle<1, 9, 47, 12, 48, 17>;
    case 11044061999ull:
      return bundle<47, 12, 48, 17, 18, 10>;
    case 170468464ull:
      return bundle<48, 17, 18, 10, 10, 0>;
    case 11058996297ull:
      return bundle<9, 17, 46, 10, 19, 10>;
    case 10941931603ull:
      return bundle<19, 1, 10, 12, 12, 10>;
    case 10917319233ull:
      return bundle<1, 9, 17, 46, 10, 10>;
    case 50719883784ull:
      return bundle<8, 8, 0, 9, 15, 47>;
    case 9683164242ull:
      return bundle<18, 49, 21, 10, 1, 9>;
    case 4568163120ull:
      return bundle<48, 12, 10, 18, 16, 4>;
    case 168887434ull:
      return bundle<10, 18, 16, 4, 10, 0>;
    case 8757747984ull:
      return bundle<16, 4, 10, 0, 10, 8>;
    case 136355850ull:
      return bundle<10, 0, 10, 8, 8, 0>;
    case 11072995850ull:
      return bundle<10, 8, 8, 0, 20, 10>;
    case 136921096ull:
      return bundle<8, 0, 20, 10, 8, 0>;
    case 11072995988ull:
      return bundle<20, 10, 8, 0, 20, 10>;
    case 237584392ull:
      return bundle<8, 0, 20, 10, 14, 0>;
    case 17968456340ull:
      return bundle<20, 10, 14, 0, 47, 16>;
    case 52919726094ull:
      return bundle<14, 0, 47, 16, 18, 49>;
    case 11102659631ull:
      return bundle<47, 16, 18, 49, 21, 10>;
    case 1225826881ull:
      return bundle<1, 9, 10, 4, 9, 1>;
    case 8725217738ull:
      return bundle<10, 7, 4, 4, 8, 8>;
    case 50142038828ull:
      return bundle<44, 44, 44, 44, 44, 46>;
    case 49697973056ull:
      return bundle<0, 13, 46, 14, 18, 46>;
    case 11814355632ull:
      return bundle<48, 10, 12, 12, 0, 11>;
    case 9683337996ull:
      return bundle<12, 12, 0, 11, 1, 9>;
    case 4465103552ull:
      return bundle<0, 11, 1, 9, 10, 4>;
    case 48524508111ull:
      return bundle<15, 47, 19, 18, 12, 45>;
    case 21626143379ull:
      return bundle<19, 10, 12, 1, 9, 20>;
    case 1246793804ull:
      return bundle<12, 1, 9, 20, 10, 1>;
    case 47613796366ull:
      return bundle<14, 0, 14, 0, 22, 44>;
    case 26519625742ull:
      return bundle<14, 0, 22, 44, 44, 24>;
    case 9015839510ull:
      return bundle<22, 44, 44, 24, 25, 8>;
    case 8994788908ull:
      return bundle<44, 24, 25, 8, 24, 8>;
    case 21144454030ull:
      return bundle<14, 14, 44, 19, 44, 19>;
    case 53389070409ull:
      return bundle<9, 1, 9, 15, 46, 49>;
    case 51871140652ull:
      return bundle<44, 44, 44, 48, 19, 48>;
    case 23768342670ull:
      return bundle<14, 2, 2, 45, 8, 22>;
    case 140020546ull:
      return bundle<2, 45, 8, 22, 8, 0>;
    case 15183414664ull:
      return bundle<8, 22, 8, 0, 9, 14>;
    case 48556969992ull:
      return bundle<8, 0, 9, 14, 14, 45>;
    case 26201088905ull:
      return bundle<9, 14, 14, 45, 25, 24>;
    case 27621694286ull:
      return bundle<14, 45, 25, 24, 46, 25>;
    case 14280086157ull:
      return bundle<13, 10, 13, 10, 19, 13>;
    case 20572353165ull:
      return bundle<13, 10, 19, 13, 10, 19>;
    case 21211581228ull:
      return bundle<44, 44, 48, 19, 48, 19>;
    case 21626135762ull:
      return bundle<18, 19, 10, 1, 9, 20>;
    case 13088854674ull:
      return bundle<18, 10, 1, 10, 12, 12>;
    case 19658900236ull:
      return bundle<12, 12, 48, 48, 19, 18>;
    case 170468557ull:
      return bundle<13, 19, 18, 10, 10, 0>;
    case 13626295052ull:
      return bundle<12, 12, 12, 12, 44, 12>;
    case 21218118444ull:
      return bundle<44, 44, 44, 44, 48, 19>;
    case 21178018604ull:
      return bundle<44, 44, 46, 19, 46, 19>;
    case 16343138304ull:
      return bundle<0, 0, 8, 8, 14, 15>;
    case 1246313294ull:
      return bundle<14, 45, 19, 18, 10, 1>;
    case 50175986572ull:
      return bundle<12, 46, 12, 46, 46, 46>;
    case 21211581358ull:
      return bundle<46, 46, 48, 19, 48, 19>;
    case 13086277644ull:
      return bundle<12, 0, 12, 0, 12, 12>;
    case 201376556ull:
      return bundle<44, 12, 12, 0, 12, 0>;
    case 13089423372ull:
      return bundle<12, 0, 12, 12, 12, 12>;
    case 21177625472ull:
      return bundle<0, 46, 14, 18, 46, 19>;
    case 13626297132ull:
      return bundle<44, 44, 12, 12, 44, 12>;
    case 13626426124ull:
      return bundle<12, 12, 44, 12, 44, 12>;
    case 13216302320ull:
      return bundle<48, 19, 12, 48, 19, 12>;
    case 21209627660ull:
      return bundle<12, 48, 19, 12, 48, 19>;
    case 13057839890ull:
      return bundle<18, 12, 45, 19, 10, 12>;
    case 13055861997ull:
      return bundle<45, 19, 10, 12, 10, 12>;
    case 21176705536ull:
      return bundle<0, 8, 46, 14, 46, 19>;
    case 307159982ull:
      return bundle<46, 14, 46, 19, 18, 0>;
    case 49593525486ull:
      return bundle<46, 19, 18, 0, 12, 46>;
    case 19574341650ull:
      return bundle<18, 0, 12, 46, 14, 18>;
    case 47986033420ull:
      return bundle<12, 12, 12, 12, 44, 44>;
    case 47986164490ull:
      return bundle<10, 12, 44, 12, 44, 44>;
    case 13157598224ull:
      return bundle<16, 16, 16, 16, 16, 12>;
    case 50719933185ull:
      return bundle<1, 12, 12, 9, 15, 47>;
    case 23324299272ull:
      return bundle<8, 0, 9, 15, 46, 21>;
    case 1247208393ull:
      return bundle<9, 15, 46, 21, 10, 1>;
    default:
      return nullptr;
  }
}

// Work backwards to minimize indirect jumps. A longer shape can remove
// two dispatches, but may prevent an even better match at the next pair.
__attribute__((noinline)) void schedule(Pair* pairs, const uint16_t* tags,
                                        unsigned count) {
  uint16_t cost[WholeLoop::kLimit / 2 + 1];
  cost[count] = 0;
  for (unsigned i = count; i--;) {
    cost[i] = 1 + cost[i + 1];
    if (i + 1 >= count) {
      continue;
    }
    uint64_t key = tags[i] | (uint64_t(tags[i + 1]) << 12);
    if (i + 2 < count && cost[i + 3] + 1 < cost[i]) {
      if (auto fn = choose6(key | (uint64_t(tags[i + 2]) << 24))) {
        pairs[i].fn = fn;
        cost[i] = 1 + cost[i + 3];
      }
    }
    if (cost[i + 2] + 1 < cost[i]) {
      if (auto fn = choose4(key)) {
        pairs[i].fn = fn;
        cost[i] = 1 + cost[i + 2];
      }
    }
  }
}
