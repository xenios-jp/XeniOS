# CTR decrements at full width. The branch tests the low 32 bits.
# Use bounded forward branches so a failure cannot hang the suite.
test_bdnz_upper_word:
  #_ REGISTER_IN r3 0x0000000100000001
  mtctr r3
  li r4, 0
  bdnz 1f
  li r4, 1
1:
  mfctr r5
  blr
  #_ REGISTER_OUT r4 1
  #_ REGISTER_OUT r5 0x0000000100000000

test_bdz_upper_word:
  #_ REGISTER_IN r3 0xFFFFFFFF00000001
  mtctr r3
  li r4, 0
  bdz 1f
  li r4, 1
1:
  mfctr r5
  blr
  #_ REGISTER_OUT r4 0
  #_ REGISTER_OUT r5 0xFFFFFFFF00000000

test_bdnz_borrow:
  #_ REGISTER_IN r3 0x0000000100000000
  mtctr r3
  li r4, 0
  bdnz 1f
  li r4, 1
1:
  mfctr r5
  blr
  #_ REGISTER_OUT r4 0
  #_ REGISTER_OUT r5 0x00000000FFFFFFFF

test_bdnzlr_upper_word:
  #_ REGISTER_IN r3 0x0000000100000001
  mtctr r3
  li r4, 0
  bdnzlr
  li r4, 1
  blr
  #_ REGISTER_OUT r4 1
