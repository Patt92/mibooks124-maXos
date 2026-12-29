#pragma once
/* The video decoder of the SC8180X, for one program at a time: /dev/malum-venus. */
namespace ravyn::sc8180x_venus {
bool publish() noexcept; /* not with malum_video=0 */
}
