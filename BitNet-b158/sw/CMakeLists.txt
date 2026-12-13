cmake_minimum_required(VERSION 3.20)
project(bitnet_b158 LANGUAGES CXX)

find_package(beethoven REQUIRED)

beethoven_build(bitnet_tb SOURCES bitnet_tb.cc)
