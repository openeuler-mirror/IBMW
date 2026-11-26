# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

from ibmw_cli.command import CommandBase
from ibmw_cli.generator.project_generator import ProjectGenerator


class GenCommand(CommandBase):
    def __init__(self):
        super().__init__()
        self.parser_ = None

    def add_arguments(self, parser, cmd_name):
        if cmd_name == "gen":
            self.parser_ = parser
            parser.add_argument("-p", "--project_cfg", help="path of the configuration yaml file.")
            parser.add_argument("-o", "--output_dir", help="directory you want to output your files.")

    def main(self, *, args=None):
        if args is None:
            self.parser_.print_help()
            return 0

        generator = ProjectGenerator(cfg_path=args.project_cfg, output_dir=args.output_dir)
        generator.generate()
        return 0
