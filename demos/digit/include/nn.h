#ifndef __DIGIT_NN_H__
#define __DIGIT_NN_H__

/* 14x14 像素进网络。隐藏层 32 个神经元，输出 10 个数字分数。
 * 权重在 nn_weights.c，由 tools/digit/train_digit.py 生成。 */
#define NN_IN   196
#define NN_HID  32
#define NN_OUT  10

extern const float nn_w1[NN_HID * NN_IN];
extern const float nn_b1[NN_HID];
extern const float nn_w2[NN_OUT * NN_HID];
extern const float nn_b2[NN_OUT];

/* in[i] 为 0..1。percent[k] 写出 0..100 的占比。返回 0..9。 */
int nn_predict(const float in[NN_IN], int percent[NN_OUT]);

#endif
