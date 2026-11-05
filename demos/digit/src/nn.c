/**
 * 手写数字网络的前向计算。
 *
 * 板子不训练。电脑已经用大量手写数字把权重调好，烧在 Flash 里。
 * 这里只回答：眼前这张 14x14 的图，更像 0 到 9 里的哪一个。
 *
 * 一层里的一个神经元做三件事：
 *   1. 每个输入像素乘以自己的权重，全部加起来
 *   2. 加上这个神经元的偏置
 *   3. 隐藏层再过 ReLU：结果是负数就当成 0，正数原样留下
 * 输出层不做第 3 步。十个分数再换成百分比，最大的那个就是识别结果。
 */

#include "nn.h"

#include <math.h>

static void layer_relu(const float *in, int n_in,
                        const float *w, const float *b, int n_out,
                        float *out)
{
    int j;
    int i;

    for (j = 0; j < n_out; j++) {
        const float *wj = w + (j * n_in);
        float sum = b[j];

        for (i = 0; i < n_in; i++) {
            sum += in[i] * wj[i];
        }
        out[j] = (sum > 0.0f) ? sum : 0.0f;
    }
}

static void layer_linear(const float *in, int n_in,
                          const float *w, const float *b, int n_out,
                          float *out)
{
    int j;
    int i;

    for (j = 0; j < n_out; j++) {
        const float *wj = w + (j * n_in);
        float sum = b[j];

        for (i = 0; i < n_in; i++) {
            sum += in[i] * wj[i];
        }
        out[j] = sum;
    }
}

int nn_predict(const float in[NN_IN], int percent[NN_OUT])
{
    float hidden[NN_HID];
    float score[NN_OUT];
    float e[NN_OUT];
    float max_s;
    float sum;
    int k;
    int best;

    layer_relu(in, NN_IN, nn_w1, nn_b1, NN_HID, hidden);
    layer_linear(hidden, NN_HID, nn_w2, nn_b2, NN_OUT, score);

    max_s = score[0];
    for (k = 1; k < NN_OUT; k++) {
        if (score[k] > max_s) {
            max_s = score[k];
        }
    }
    sum = 0.0f;
    for (k = 0; k < NN_OUT; k++) {
        e[k] = expf(score[k] - max_s);
        sum += e[k];
    }

    best = 0;
    for (k = 0; k < NN_OUT; k++) {
        int pct = 0;

        if (sum > 0.0f) {
            pct = (int)(e[k] / sum * 100.0f + 0.5f);
        }
        if (pct > 100) {
            pct = 100;
        }
        if (percent != NULL) {
            percent[k] = pct;
        }
        if (score[k] > score[best]) {
            best = k;
        }
    }
    return best;
}
