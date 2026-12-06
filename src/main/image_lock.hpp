#pragma once

// 返回锁描述符。调用方在镜像关闭后释放，格式化替换镜像时锁仍有效。
int lock_image(const char* path);

// 同一镜像可能有多个文件名。对已存在的镜像再按宿主文件的 inode 加锁。
int lock_image_file(const char* path);
