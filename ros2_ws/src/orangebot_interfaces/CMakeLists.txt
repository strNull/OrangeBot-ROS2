cmake_minimum_required(VERSION 3.8)
project(orangebot_interfaces)
find_package(ament_cmake REQUIRED)
find_package(rosidl_default_generators REQUIRED)

rosidl_generate_interfaces(${PROJECT_NAME}
  "msg/AudioFrame.msg"
  "msg/Control.msg"
  "msg/DeviceState.msg"
  "srv/Recognize.srv"
  "srv/Converse.srv"
  "srv/Synthesize.srv"
)
ament_export_dependencies(rosidl_default_runtime)
ament_package()
