cmake_minimum_required(VERSION 3.20)
project(latency LANGUAGES CXX)

find_package(beethoven REQUIRED)

beethoven_build(latency_tb SOURCES latency_tb.cc)
