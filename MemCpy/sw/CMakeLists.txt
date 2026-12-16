cmake_minimum_required(VERSION 3.20)
project(memcpy LANGUAGES CXX)

find_package(beethoven REQUIRED)

beethoven_build(memcpy_tb SOURCES memcpy_tb.cc)
